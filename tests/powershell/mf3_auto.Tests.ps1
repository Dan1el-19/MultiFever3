#Requires -Modules @{ ModuleName = 'Pester'; ModuleVersion = '5.0.0' }
# Testy tools/mf3_auto.ps1 (Pester 5): generowanie sterownika, ocena logow, scenariusze i przebieg
# jednego scenariusza z podstawionym startem gry. Nic nie dotyka prawdziwej gry.

BeforeAll {
    . (Join-Path $PSScriptRoot '../../tools/mf3_auto.ps1')

    Mock Write-Host {}
    Mock Get-GameProcess { return @() }
    Mock Test-AutoOtherGameRunning { return $false }

    $script:TemplatePath = Join-Path $PSScriptRoot '../../tools/auto/driver/mf3_auto_driver.lua'

    function New-AutoFixture {
        $root = Join-Path $TestDrive ([guid]::NewGuid().ToString('N'))
        $fx = @{
            Root = $root
            Game = Join-Path $root 'game'
            User = Join-Path $root 'appdata/Transport Fever 3'
        }
        New-Item -ItemType Directory -Force -Path $fx.Game, $fx.User | Out-Null
        Set-Content -LiteralPath (Join-Path $fx.Game 'TransportFever3.exe') -Value 'exe' -NoNewline
        $script:AutoFx = $fx
        return $fx
    }

    function New-AutoOpt {
        param($Fx, [hashtable]$Extra = @{})
        $opt = @{
            Command = 'run'; Scenario = @('smoke'); GameDir = $Fx.Game; UserDataDir = $Fx.User; Repo = 'x/y'
            Pr = 0; CiRun = 0; From = ''; Save = 'MojaKopia'; OutDir = (Join-Path $Fx.Root 'out'); TimeoutScale = 1.0
            DelaySeconds = 0; FullDump = $false; NoDump = $true; Restore = $false; NoRestore = $false; DryRun = $false
        }
        foreach ($key in $Extra.Keys) { $opt[$key] = $Extra[$key] }
        return $opt
    }

    function Get-Scenario {
        param([string]$Id)
        return @(Get-AutoScenarioList | Where-Object { $_.id -eq $Id })[0]
    }
}

Describe 'ConvertTo-LuaLiteral' {
    It 'writes scalars' {
        ConvertTo-LuaLiteral -Value $null | Should -Be 'nil'
        ConvertTo-LuaLiteral -Value $true | Should -Be 'true'
        ConvertTo-LuaLiteral -Value $false | Should -Be 'false'
        ConvertTo-LuaLiteral -Value 42 | Should -Be '42'
        ConvertTo-LuaLiteral -Value 0.5 | Should -Be '0.5'
    }

    It 'escapes strings' {
        ConvertTo-LuaLiteral -Value 'a"b\c' | Should -Be '"a\"b\\c"'
        ConvertTo-LuaLiteral -Value "x`ny" | Should -Be '"x\ny"'
        ConvertTo-LuaLiteral -Value ("a" + [char]1 + "b") | Should -Be '"a\001b"'
    }

    It 'writes ordered tables and arrays' {
        $obj = [ordered]@{ op = 'wait_sec'; sec = 3; args = @(1, 'x') }
        ConvertTo-LuaLiteral -Value $obj | Should -Be '{ ["op"] = "wait_sec", ["sec"] = 3, ["args"] = { 1, "x" } }'
    }

    It 'writes objects parsed from JSON' {
        $obj = '{"a":[1,2],"b":{"c":true}}' | ConvertFrom-Json
        ConvertTo-LuaLiteral -Value $obj | Should -Be '{ ["a"] = { 1, 2 }, ["b"] = { ["c"] = true } }'
    }
}

Describe 'New-AutoDriverSource' {
    It 'puts the scenario literal between the markers' {
        $template = "local SCENARIO = --[[MF3_AUTO_SCENARIO_BEGIN]] nil --[[MF3_AUTO_SCENARIO_END]]`nrest"
        $result = New-AutoDriverSource -Template $template -ScenarioLiteral '{ ["a"] = 1 }'
        $result.Contains('--[[MF3_AUTO_SCENARIO_BEGIN]] { ["a"] = 1 } --[[MF3_AUTO_SCENARIO_END]]') | Should -BeTrue
        $result.Contains(' nil ') | Should -BeFalse
        $result.EndsWith("`nrest") | Should -BeTrue
    }

    It 'refuses a template without markers' {
        { New-AutoDriverSource -Template 'abc' -ScenarioLiteral '{}' } | Should -Throw '*MF3_AUTO_SCENARIO*'
    }

    It 'the shipped template has the markers' {
        $text = [System.IO.File]::ReadAllText($script:TemplatePath, [System.Text.Encoding]::UTF8)
        { New-AutoDriverSource -Template $text -ScenarioLiteral '{}' } | Should -Not -Throw
    }
}

Describe 'Add-AutoAutosaveTag' {
    It 'gives each slot its own tag when two instances autosave' {
        $one = @(Add-AutoAutosaveTag -Entry @('sync=host', 'autosave=1') -SlotNumber 1 -SlotCount 2)
        $two = @(Add-AutoAutosaveTag -Entry @('sync=join', 'autosave=1') -SlotNumber 2 -SlotCount 2)
        $one | Should -Contain 'autosave_tag=slot1'
        $two | Should -Contain 'autosave_tag=slot2'
    }
    It 'keeps a tag that the scenario sets' {
        $out = @(Add-AutoAutosaveTag -Entry @('autosave=1', 'autosave_tag=mine') -SlotNumber 1 -SlotCount 2)
        $out | Should -Contain 'autosave_tag=mine'
        @($out | Where-Object { $_ -like 'autosave_tag=*' }).Count | Should -Be 1
    }
    It 'adds nothing without autosave or with a single instance' {
        @(Add-AutoAutosaveTag -Entry @('sync=host') -SlotNumber 1 -SlotCount 2).Count | Should -Be 1
        @(Add-AutoAutosaveTag -Entry @('autosave=1') -SlotNumber 1 -SlotCount 1).Count | Should -Be 1
        @(Add-AutoAutosaveTag -Entry @('autosave=0') -SlotNumber 1 -SlotCount 2).Count | Should -Be 1
    }
}

Describe 'Get-AutoMarkerEvent' {
    It 'parses MF3AUTO lines and ignores the rest' {
        $lines = @(
            'noise',
            '12:00:01 INFO MF3AUTO run=r1 slot=2 t=3.5 ev=LOAD how=last ok=true err=-',
            'MF3AUTO run=r1 slot=1 t=0.0 ev=START steps=3 title=x',
            'MF3AUTO broken line'
        )
        $events = @(Get-AutoMarkerEvent -Line $lines)
        $events.Count | Should -Be 2
        $events[0].Slot | Should -Be 2
        $events[0].T | Should -Be 3.5
        $events[0].Ev | Should -Be 'LOAD'
        $events[0].Fields['how'] | Should -Be 'last'
        $events[0].Fields['ok'] | Should -Be 'true'
        $events[1].Ev | Should -Be 'START'
    }
}

Describe 'Get-AutoLogPath' {
    It 'bridge.log: rotated generation first, missing files skipped' {
        $dir = Join-Path $TestDrive ([guid]::NewGuid().ToString('N'))
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        Set-Content -LiteralPath (Join-Path $dir 'bridge.log') -Value 'a'
        Set-Content -LiteralPath (Join-Path $dir 'bridge.log.1') -Value 'b'
        $paths = @(Get-AutoLogPath -Dir $dir -Name 'bridge.log')
        $paths.Count | Should -Be 2
        Split-Path -Leaf $paths[0] | Should -Be 'bridge.log.1'
        Split-Path -Leaf $paths[1] | Should -Be 'bridge.log'
    }

    It 'commands.log: one file per pid (and the old name), each with .1 before the current file' {
        $dir = Join-Path $TestDrive ([guid]::NewGuid().ToString('N'))
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        foreach ($name in @('commands.log', 'commands_100.log', 'commands_100.log.1', 'commands_200.log', 'commands_x.log', 'bridge.log')) {
            Set-Content -LiteralPath (Join-Path $dir $name) -Value 'x'
        }
        $names = @(Get-AutoLogPath -Dir $dir -Name 'commands.log' | ForEach-Object { Split-Path -Leaf $_ })
        $names | Should -Be @('commands.log', 'commands_100.log.1', 'commands_100.log', 'commands_200.log')
    }

    It 'returns nothing for a missing folder' {
        @(Get-AutoLogPath -Dir (Join-Path $TestDrive 'nie_ma') -Name 'commands.log').Count | Should -Be 0
    }
}

Describe 'Get-AutoDriverEvent' {
    It 'merges stdout.txt and bridge.log driver lines, counts a line present in both once, sorts by slot and time' {
        $logs = @{
            'stdout.txt' = @('MF3AUTO run=r slot=1 t=1.0 ev=START steps=2', 'MF3AUTO run=r slot=2 t=1.0 ev=START steps=2')
            'bridge.log' = @(
                '2026-12-05T08:00:00Z pid=100 auto tid=5: MF3AUTO run=r slot=1 t=1.0 ev=START steps=2',
                '2026-12-05T08:00:09Z pid=100 auto tid=5: MF3AUTO run=r slot=1 t=9.0 ev=DONE',
                '2026-12-05T08:00:04Z pid=200 auto tid=5: MF3AUTO run=r slot=2 t=4.0 ev=MARK label=x',
                '2026-12-05T08:00:05Z pid=200 sync: session running'
            )
            'commands.log' = @()
        }
        $events = @(Get-AutoDriverEvent -Logs $logs)
        $events.Count | Should -Be 4
        ($events | ForEach-Object { "$($_.Slot):$($_.Ev)" }) -join ',' | Should -Be '1:START,1:DONE,2:START,2:MARK'
        $events[0].Raw | Should -Be 'MF3AUTO run=r slot=1 t=1.0 ev=START steps=2'
    }
    It 'works with empty logs' {
        $logs = @{ 'stdout.txt' = @(); 'bridge.log' = @(); 'commands.log' = @() }
        @(Get-AutoDriverEvent -Logs $logs).Count | Should -Be 0
    }
}

Describe 'Test-AutoCheck' {
    BeforeAll {
        $script:Logs = @{
            'stdout.txt' = @('MF3AUTO run=r slot=1 t=1.0 ev=LOAD how=last ok=true err=-', 'MF3ALLOCPROBE DONE bad=0 missing=0')
            'bridge.log' = @('t pid=100 sync: STOPPED: world changed or exited (a)', 't pid=200 sync: session running', 'cont pid=100 other')
            'commands.log' = @()
        }
        $script:Pids = @{ '1' = '100'; '2' = '200' }
        $script:Events = @(Get-AutoMarkerEvent -Line $script:Logs['stdout.txt'])
        $script:Codes = @{ '1' = 0 }
    }

    It 'passes when the pattern is found in the right slot' {
        $check = [pscustomobject]@{ id = 'X'; type = 'log'; file = 'bridge.log'; pattern = 'STOPPED'; slot = 1 }
        $r = Test-AutoCheck -Check $check -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes $script:Codes -Instances 2
        $r.Status | Should -Be 'PASS'
        $r.Count | Should -Be 1
        $r.Evidence | Should -BeLike '*STOPPED*'
    }

    It 'fails when the slot has no match and honours any' {
        $check = [pscustomobject]@{ id = 'X'; type = 'log'; file = 'bridge.log'; pattern = 'STOPPED'; slot = 2 }
        (Test-AutoCheck -Check $check -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes $script:Codes -Instances 2).Status | Should -Be 'FAIL'
        $any = [pscustomobject]@{ id = 'X'; type = 'log'; file = 'bridge.log'; pattern = 'STOPPED' }
        (Test-AutoCheck -Check $any -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes $script:Codes -Instances 2).Status | Should -Be 'PASS'
    }

    It 'slot all needs a match in every instance' {
        $check = [pscustomobject]@{ id = 'X'; type = 'log'; file = 'bridge.log'; pattern = 'session running'; slot = 'all' }
        $r = Test-AutoCheck -Check $check -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes $script:Codes -Instances 2
        $r.Status | Should -Be 'FAIL'
        $r.Evidence | Should -BeLike 'slot 1*'
    }

    It 'supports max (absence) and levels warn and info' {
        $absent = [pscustomobject]@{ id = 'X'; type = 'log'; file = 'bridge.log'; pattern = 'DESYNC'; max = 0 }
        (Test-AutoCheck -Check $absent -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes $script:Codes -Instances 1).Status | Should -Be 'PASS'
        $present = [pscustomobject]@{ id = 'X'; type = 'log'; file = 'bridge.log'; pattern = 'STOPPED'; max = 0 }
        (Test-AutoCheck -Check $present -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes $script:Codes -Instances 1).Status | Should -Be 'FAIL'
        $warn = [pscustomobject]@{ id = 'X'; type = 'log'; file = 'bridge.log'; pattern = 'nic'; level = 'warn' }
        (Test-AutoCheck -Check $warn -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes $script:Codes -Instances 1).Status | Should -Be 'WARN'
        $info = [pscustomobject]@{ id = 'X'; type = 'log'; file = 'bridge.log'; pattern = 'nic'; level = 'info' }
        (Test-AutoCheck -Check $info -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes $script:Codes -Instances 1).Status | Should -Be 'INFO'
    }

    It 'explains an empty log file' {
        $check = [pscustomobject]@{ id = 'X'; type = 'log'; file = 'commands.log'; pattern = 'gametime' }
        $r = Test-AutoCheck -Check $check -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes $script:Codes -Instances 1
        $r.Status | Should -Be 'FAIL'
        $r.Evidence | Should -BeLike '*commands.log*'
    }

    It 'checks driver events and downgrades them with two instances' {
        $check = [pscustomobject]@{ id = 'X'; type = 'driver'; ev = 'LOAD'; match = 'ok=true' }
        (Test-AutoCheck -Check $check -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes $script:Codes -Instances 1).Status | Should -Be 'PASS'
        $missing = [pscustomobject]@{ id = 'X'; type = 'driver'; ev = 'SAVE_CB' }
        (Test-AutoCheck -Check $missing -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes $script:Codes -Instances 1).Status | Should -Be 'FAIL'
        (Test-AutoCheck -Check $missing -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes $script:Codes -Instances 2).Status | Should -Be 'WARN'
    }

    It 'checks exit codes' {
        $check = [pscustomobject]@{ id = 'X'; type = 'exit'; slot = 1; code = 0 }
        (Test-AutoCheck -Check $check -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes @{ '1' = 0 } -Instances 1).Status | Should -Be 'PASS'
        (Test-AutoCheck -Check $check -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes @{ '1' = 3 } -Instances 1).Status | Should -Be 'FAIL'
        (Test-AutoCheck -Check $check -Logs $script:Logs -Pids $script:Pids -Events $script:Events -ExitCodes @{} -Instances 1).Status | Should -Be 'FAIL'
    }
}

Describe 'Test-AutoCheck: pair' {
    BeforeAll {
        $script:PairPattern = 'op=probe status=ok balance=(?<val>-?\d+) .*\blabel=(?<key>\w+)'
        $script:PairPids = @{ '1' = '100'; '2' = '200' }
        function New-PairLogs {
            param([string[]]$Host1, [string[]]$Join1)
            return @{
                'stdout.txt' = @()
                'commands.log' = @()
                'bridge.log' = @($Host1 | ForEach-Object { "t pid=100 $_" }) + @($Join1 | ForEach-Object { "t pid=200 $_" })
            }
        }
    }

    It 'passes when both instances report equal values for a key (the last value per key counts)' {
        $logs = New-PairLogs -Host1 @(
            'MF3AGENT result id=j1_1 op=probe status=ok balance=900 label=final',
            'MF3AGENT result id=j1_2 op=probe status=ok balance=1000 label=final',
            'MF3AGENT result id=j1_3 op=probe status=ok balance=1000 label=other'
        ) -Join1 @('MF3AGENT result id=j2_1 op=probe status=ok balance=1000 label=final')
        $check = [pscustomobject]@{ id = 'X'; type = 'pair'; file = 'bridge.log'; pattern = $script:PairPattern }
        $r = Test-AutoCheck -Check $check -Logs $logs -Pids $script:PairPids -Events @() -ExitCodes @{} -Instances 2
        $r.Status | Should -Be 'PASS'
        $r.Count | Should -Be 1
        $r.Evidence | Should -BeLike '*final*'
    }

    It 'fails and names the key when the instances differ' {
        $logs = New-PairLogs -Host1 @('MF3AGENT result id=j1_1 op=probe status=ok balance=1000 label=final') `
            -Join1 @('MF3AGENT result id=j2_1 op=probe status=ok balance=-2000 label=final')
        $check = [pscustomobject]@{ id = 'X'; type = 'pair'; file = 'bridge.log'; pattern = $script:PairPattern }
        $r = Test-AutoCheck -Check $check -Logs $logs -Pids $script:PairPids -Events @() -ExitCodes @{} -Instances 2
        $r.Status | Should -Be 'FAIL'
        $r.Evidence | Should -BeLike '*final slot1=1000 slot2=-2000*'
    }

    It 'fails when no key was reported by both instances, and honours min' {
        $logs = New-PairLogs -Host1 @('MF3AGENT result id=j1_1 op=probe status=ok balance=1000 label=a') `
            -Join1 @('MF3AGENT result id=j2_1 op=probe status=ok balance=1000 label=b')
        $check = [pscustomobject]@{ id = 'X'; type = 'pair'; file = 'bridge.log'; pattern = $script:PairPattern }
        $r = Test-AutoCheck -Check $check -Logs $logs -Pids $script:PairPids -Events @() -ExitCodes @{} -Instances 2
        $r.Status | Should -Be 'FAIL'
        $r.Evidence | Should -BeLike 'no key reported by both*'
        $logs2 = New-PairLogs -Host1 @('MF3AGENT result id=j1_1 op=probe status=ok balance=1 label=a') `
            -Join1 @('MF3AGENT result id=j2_1 op=probe status=ok balance=1 label=a')
        $two = [pscustomobject]@{ id = 'X'; type = 'pair'; file = 'bridge.log'; pattern = $script:PairPattern; min = 2 }
        (Test-AutoCheck -Check $two -Logs $logs2 -Pids $script:PairPids -Events @() -ExitCodes @{} -Instances 2).Status | Should -Be 'FAIL'
    }

    It 'needs a pattern and is accepted by the scenario validator' {
        $noPattern = '{"id":"X","slots":[{"steps":[{"op":"mark"}]}],"checks":[{"id":"a","type":"pair"}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $noPattern -Source 't' } | Should -Throw '*pattern*'
        $ok = '{"id":"X","slots":[{"steps":[{"op":"job","job":"caps"}]}],"checks":[{"id":"a","type":"pair","pattern":"(?<key>k)=(?<val>v)"}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $ok -Source 't' } | Should -Not -Throw
    }
}

Describe 'D_build_suite scenario' {
    It 'is shipped in group D for two instances, enables the agent on both and drives it with job steps' {
        $scenario = Get-Scenario -Id 'D_build_suite'
        $scenario | Should -Not -BeNullOrEmpty
        $scenario.group | Should -Be 'D'
        @($scenario.slots).Count | Should -Be 2
        foreach ($slot in @($scenario.slots)) {
            @($slot.config) | Should -Contain 'auto_jobs=1'
            @($slot.config) | Should -Contain 'world_sums=1'
            @($slot.steps | Where-Object { $_.op -eq 'job' }).Count | Should -BeGreaterThan 5
            @($slot.steps | Where-Object { $_.op -eq 'quit' }).Count | Should -Be 1
        }
        @($scenario.checks | Where-Object { $_.type -eq 'pair' }).Count | Should -BeGreaterOrEqual 3
    }

    It 'plans the same sites on both instances before anything is built' {
        $scenario = Get-Scenario -Id 'D_build_suite'
        $slots = @($scenario.slots)
        $hostSteps = @($slots[0].steps)
        $joinSteps = @($slots[1].steps)
        $hostPlan = @($hostSteps | Where-Object { $_.op -eq 'job' -and $_.job -like 'site *' } | ForEach-Object { $_.job })
        $joinPlan = @($joinSteps | Where-Object { $_.op -eq 'job' -and $_.job -like 'site *' } | ForEach-Object { $_.job })
        $hostPlan.Count | Should -Be 5
        ($hostPlan -join '|') | Should -Be ($joinPlan -join '|')
        $firstBuild = @($hostSteps | Where-Object { $_.op -eq 'job' -and $_.job -like 'build *' })[0]
        $lastPlan = @($hostSteps | Where-Object { $_.op -eq 'job' -and $_.job -like 'site *' })[-1]
        [array]::IndexOf($hostSteps, $lastPlan) | Should -BeLessThan ([array]::IndexOf($hostSteps, $firstBuild))
    }

    It 'is selected by group D' {
        @(Select-AutoScenario -All @(Get-AutoScenarioList) -Name @('D')).Count | Should -Be 1
    }

    It 'switches the cost booking on for both instances (build_costs=1, D-123)' {
        $scenario = Get-Scenario -Id 'D_build_suite'
        foreach ($slot in @($scenario.slots)) {
            @($slot.config) | Should -Contain 'build_costs=1'
            @($slot.config) | Should -Contain 'build_wire=1'
        }
        @($scenario.checks | Where-Object { $_.id -like 'M.*' }).Count | Should -BeGreaterOrEqual 3
    }

    It 'expects no booking on its save, where building is free (D-126)' {
        $scenario = Get-Scenario -Id 'D_build_suite'
        $check = @($scenario.checks | Where-Object { $_.id -eq 'M.free_no_book' })
        $check.Count | Should -Be 1
        $check[0].max | Should -Be 0
        $costs = Get-Scenario -Id 'D_build_suite_costs'
        @($costs.checks | Where-Object { $_.id -eq 'M.free_no_book' }).Count | Should -Be 0
        $notFree = @($costs.checks | Where-Object { $_.id -eq 'M.not_free' })
        $notFree.Count | Should -Be 1
        (Get-AutoProp -Object $notFree[0] -Name 'level' -Default 'fail') | Should -Be 'fail'
    }
}

Describe 'D_build_suite_costs scenario' {
    It 'repeats the steps and the config of D_build_suite on a save with costs' {
        $base = Get-Scenario -Id 'D_build_suite'
        $costs = Get-Scenario -Id 'D_build_suite_costs'
        $costs | Should -Not -BeNullOrEmpty
        $costs.group | Should -Be 'D_costs'
        $baseSlots = @($base.slots)
        $costSlots = @($costs.slots)
        $costSlots.Count | Should -Be $baseSlots.Count
        for ($i = 0; $i -lt $baseSlots.Count; $i++) {
            ($costSlots[$i].steps | ConvertTo-Json -Depth 8 -Compress) | Should -Be ($baseSlots[$i].steps | ConvertTo-Json -Depth 8 -Compress)
            (@($costSlots[$i].config) -join '|') | Should -Be (@($baseSlots[$i].config) -join '|')
        }
    }

    It 'makes the money checks strict and asks for a balance other than 0' {
        $costs = Get-Scenario -Id 'D_build_suite_costs'
        foreach ($id in @('M.carried', 'M.compared', 'M.book_failed', 'M.live', 'P.balance')) {
            $check = @($costs.checks | Where-Object { $_.id -eq $id })
            $check.Count | Should -Be 1
            (Get-AutoProp -Object $check[0] -Name 'level' -Default 'fail') | Should -Not -Be 'warn'
        }
    }

    It 'is not run by group D (it needs another save)' {
        @(Select-AutoScenario -All @(Get-AutoScenarioList) -Name @('D') | ForEach-Object { $_.id }) | Should -Not -Contain 'D_build_suite_costs'
        @(Select-AutoScenario -All @(Get-AutoScenarioList) -Name @('D_costs')).Count | Should -Be 1
    }
}

Describe 'D_build_suite_rail scenario' {
    It 'repeats the steps and the config of D_build_suite on a save with a track' {
        $base = Get-Scenario -Id 'D_build_suite'
        $rail = Get-Scenario -Id 'D_build_suite_rail'
        $rail | Should -Not -BeNullOrEmpty
        $rail.group | Should -Be 'D_rail'
        $baseSlots = @($base.slots)
        $railSlots = @($rail.slots)
        $railSlots.Count | Should -Be $baseSlots.Count
        # the rail scenario asks the agent for the game's own track list in the plan of T1 (D-138), plans the road RJ after
        # the station and waits longer for the station's stretch (D-141); the waits, RJ and the stretch wait are left out here
        $core = {
            param($Steps)
            $kept = @($Steps | Where-Object {
                    $job = if ($_.PSObject.Properties['job']) { [string]$_.job } else { '' }
                    $_.op -ne 'wait_sec' -and $job -notlike 'site name=RJ*' -and $job -notlike 'wait_edge site=TS*'
                })
            return ($kept | ConvertTo-Json -Depth 8 -Compress)
        }
        for ($i = 0; $i -lt $baseSlots.Count; $i++) {
            ((& $core $railSlots[$i].steps) -replace ' catalog=1', '') | Should -Be (& $core $baseSlots[$i].steps)
            (@($railSlots[$i].config) -join '|') | Should -Be (@($baseSlots[$i].config) -join '|')
        }
    }

    It 'builds the station on the host and plans and waits for its stretch on the join (D-125)' {
        $base = Get-Scenario -Id 'D_build_suite'
        $hostJobs = @($base.slots[0].steps | Where-Object { $_.op -eq 'job' } | ForEach-Object { $_.job })
        $joinJobs = @($base.slots[1].steps | Where-Object { $_.op -eq 'job' } | ForEach-Object { $_.job })
        $hostJobs | Should -Contain 'station site=T1 name=TS'
        $joinJobs | Should -Contain 'station site=T1 name=TS plan=1'
        $joinJobs | Should -Contain 'wait_edge site=TS timeout=150'
    }

    It 'plans the join road after the station on both instances and waits long enough for the station (D-141)' {
        $rail = Get-Scenario -Id 'D_build_suite_rail'
        $hostJobs = @($rail.slots[0].steps | Where-Object { $_.op -eq 'job' } | ForEach-Object { $_.job })
        $joinJobs = @($rail.slots[1].steps | Where-Object { $_.op -eq 'job' } | ForEach-Object { $_.job })
        $rj = 'site name=RJ kind=road len=70 rot=5'
        @($hostJobs | Where-Object { $_ -eq $rj }).Count | Should -Be 1
        @($joinJobs | Where-Object { $_ -eq $rj }).Count | Should -Be 1
        $hostJobs.IndexOf($rj) | Should -BeGreaterThan $hostJobs.IndexOf('station site=T1 name=TS')
        $joinJobs.IndexOf($rj) | Should -BeGreaterThan $joinJobs.IndexOf('wait_edge site=TS timeout=480')
    }

    It 'makes the track, the station and the stretch strict' {
        $rail = Get-Scenario -Id 'D_build_suite_rail'
        foreach ($id in @('T.track', 'T.station_plan', 'T.station_equal', 'T.station_built', 'T.stretch_join', 'B.job_unsupported')) {
            $check = @($rail.checks | Where-Object { $_.id -eq $id })
            $check.Count | Should -Be 1
            (Get-AutoProp -Object $check[0] -Name 'level' -Default 'fail') | Should -Not -Be 'warn'
        }
    }

    It 'is not run by group D (it needs another save)' {
        @(Select-AutoScenario -All @(Get-AutoScenarioList) -Name @('D') | ForEach-Object { $_.id }) | Should -Not -Contain 'D_build_suite_rail'
        @(Select-AutoScenario -All @(Get-AutoScenarioList) -Name @('D_rail')).Count | Should -Be 1
    }
}

Describe 'New-AutoExtraMod' {
    BeforeEach {
        $script:Repo = Join-Path $TestDrive ([guid]::NewGuid().ToString('N'))
        New-Item -ItemType Directory -Force -Path (Join-Path $script:Repo 'mod/mf3_bridge/content'), (Join-Path $script:Repo 'mod/mf3_codec') | Out-Null
        Set-Content -LiteralPath (Join-Path $script:Repo 'mod/mf3_bridge/mod.json') -Value '{}' -NoNewline
        Set-Content -LiteralPath (Join-Path $script:Repo 'mod/mf3_codec/wire.lua') -Value 'wire' -NoNewline
        Mock Get-AutoRoot { return $script:Repo }
        $script:Spec = [pscustomobject]@{ Path = 'mod/mf3_bridge'; Include = @([pscustomobject]@{ From = 'mod/mf3_codec'; To = 'content/mf3_codec' }) }
    }

    It 'installs a mod that has its own mf3_include.json from the repository (the installer resolves the folders next to it)' {
        Set-Content -LiteralPath (Join-Path $script:Repo 'mod/mf3_bridge/mf3_include.json') -Value '{"include":[{"from":"../mf3_codec","to":"content/mf3_codec"}]}' -NoNewline
        $dir = New-AutoExtraMod -Spec $script:Spec -Root (Join-Path $TestDrive 'staging')
        $dir | Should -Be (Join-Path $script:Repo 'mod/mf3_bridge')
    }

    It 'copies the mod and its includes into the staging folder when there is no manifest' {
        $dir = New-AutoExtraMod -Spec $script:Spec -Root (Join-Path $TestDrive 'staging2')
        Test-Path -LiteralPath (Join-Path $dir 'content/mf3_codec/wire.lua') | Should -BeTrue
    }
}

Describe 'New-AutoErrorOutcome' {
    It 'turns an exception into a FAIL outcome with the message, and writes error.txt' {
        $runDir = Join-Path $TestDrive 'err_run'
        $scenario = [pscustomobject]@{ id = 'D_build_suite'; title = 'Suite' }
        try { throw 'boom in the scenario' } catch { $record = $_ }
        $outcome = New-AutoErrorOutcome -Scenario $scenario -ErrorRecord $record -RunDir $runDir
        $outcome.Id | Should -Be 'D_build_suite'
        $outcome.Verdict | Should -Be 'FAIL'
        @($outcome.Result)[0].Status | Should -Be 'FAIL'
        @($outcome.Result)[0].Evidence | Should -BeLike '*boom in the scenario*'
        (Get-Content -LiteralPath (Join-Path $runDir 'D_build_suite/error.txt') -Raw) | Should -BeLike '*boom in the scenario*'
        $text = Format-AutoComment -Outcome @($outcome) -Save 'S' -Source 'already installed' -Head 'abc'
        $text | Should -BeLike '*| runner | FAIL |*boom in the scenario*'
    }
}

Describe 'Format-AutoComment' {
    It 'lists the scenarios and only the checks that did not pass, in English' {
        $outcome = @(
            [pscustomobject]@{ Id = 'D_build_suite'; Title = 'Suite'; Verdict = 'FAIL'; Dir = 'x'; Result = @(
                    [pscustomobject]@{ Id = 'B.host_builds'; Title = 'builds'; Status = 'PASS'; Count = 4; Evidence = 'e' },
                    [pscustomobject]@{ Id = 'P.balance'; Title = 'balance'; Status = 'FAIL'; Count = 0; Evidence = 'differ: final slot1=1 slot2=2' },
                    [pscustomobject]@{ Id = 'X.resync_host'; Title = 'resync'; Status = 'WARN'; Count = 0; Evidence = '' }) },
            [pscustomobject]@{ Id = 'other'; Title = 'Skipped'; Verdict = 'SKIP'; Dir = 'y'; Result = @() }
        )
        $text = Format-AutoComment -Outcome $outcome -Save 'MF3_TEST_B' -Source 'CI artifact of PR #83' -Head 'abc1234'
        $text | Should -BeLike '*## In-game test automation result*'
        $text | Should -BeLike '*abc1234*'
        $text | Should -BeLike '*| D_build_suite | FAIL | Suite |*'
        $text | Should -BeLike '*| P.balance | FAIL |*differ: final slot1=1 slot2=2*'
        $text | Should -BeLike '*| X.resync_host | WARN |*'
        $text | Should -Not -BeLike '*| B.host_builds | PASS |*'
        $text | Should -BeLike '*1 of 3 checks passed or informational*'
    }

    It 'truncates an oversized comment' {
        $rows = 1..2000 | ForEach-Object { [pscustomobject]@{ Id = "c$_"; Title = ('t' * 30); Status = 'FAIL'; Count = 0; Evidence = ('e' * 30) } }
        $outcome = @([pscustomobject]@{ Id = 'big'; Title = 'Big'; Verdict = 'FAIL'; Dir = 'x'; Result = $rows })
        $text = Format-AutoComment -Outcome $outcome -Save '' -Source 'already installed' -Head 'abc'
        $text.Length | Should -BeLessThan 60100
        $text | Should -BeLike '*(truncated)*'
    }
}

Describe 'Test-AutoCheck: common i file' {
    BeforeAll {
        $script:Logs2 = @{
            'stdout.txt' = @()
            'commands.log' = @()
            'bridge.log' = @(
                't pid=100 sync: autosave saved reason=ordered slot=1 seq=3 tick=420 took_ms=2000',
                't pid=100 sync: autosave saved reason=ordered slot=2 seq=4 tick=900 took_ms=2000',
                't pid=200 sync: autosave saved reason=ordered slot=1 seq=3 tick=420 took_ms=2500',
                't pid=200 sync: autosave saved reason=ordered slot=2 seq=4 tick=901 took_ms=2500'
            )
        }
        $script:Pids2 = @{ '1' = '100'; '2' = '200' }
    }

    It 'common: counts values of the named groups that occur in every instance' {
        $check = [pscustomobject]@{ id = 'X'; type = 'common'; file = 'bridge.log'; pattern = 'autosave saved .*seq=(?<seq>\d+) tick=(?<tick>\d+)' }
        $r = Test-AutoCheck -Check $check -Logs $script:Logs2 -Pids $script:Pids2 -Events @() -ExitCodes @{} -Instances 2
        $r.Status | Should -Be 'PASS'
        $r.Count | Should -Be 1
        $r.Evidence | Should -Be 'seq=3 tick=420'
    }

    It 'common: fails with a per-instance summary when nothing is shared, honours min' {
        $none = [pscustomobject]@{ id = 'X'; type = 'common'; file = 'bridge.log'; pattern = 'autosave saved .*seq=(?<seq>\d+) tick=(?<tick>9\d\d)' }
        $r = Test-AutoCheck -Check $none -Logs $script:Logs2 -Pids $script:Pids2 -Events @() -ExitCodes @{} -Instances 2
        $r.Status | Should -Be 'FAIL'
        $r.Evidence | Should -BeLike '*0'
        $two = [pscustomobject]@{ id = 'X'; type = 'common'; file = 'bridge.log'; pattern = 'autosave saved .*seq=(?<seq>\d+) tick=(?<tick>\d+)'; min = 2 }
        (Test-AutoCheck -Check $two -Logs $script:Logs2 -Pids $script:Pids2 -Events @() -ExitCodes @{} -Instances 2).Status | Should -Be 'FAIL'
    }

    It 'file: finds non-empty files changed after the start, in a sub folder, recursively' {
        $root = Join-Path $TestDrive ([guid]::NewGuid().ToString('N'))
        $mf3 = Join-Path $root 'mf3'
        $save = Join-Path $root 'save/sub'
        New-Item -ItemType Directory -Force -Path $mf3, $save | Out-Null
        Set-Content -LiteralPath (Join-Path $mf3 'commands_1.log') -Value 'x'
        Set-Content -LiteralPath (Join-Path $mf3 'commands_2.log') -Value 'y'
        Set-Content -LiteralPath (Join-Path $mf3 'commands_3.log') -Value '' -NoNewline
        Set-Content -LiteralPath (Join-Path $mf3 'commands_2.log.1') -Value 'z'
        Set-Content -LiteralPath (Join-Path $save 'mf3_autosave_1.sav') -Value 'sav'
        $dirs = @{ UserData = $root; Mf3 = $mf3 }
        $past = (Get-Date).AddMinutes(-5)
        $logs = @{ 'stdout.txt' = @(); 'bridge.log' = @(); 'commands.log' = @() }

        $files = [pscustomobject]@{ id = 'F'; type = 'file'; dir = 'mf3'; glob = 'commands_*.log'; nonempty = $true; min = 2 }
        $r = Test-AutoCheck -Check $files -Logs $logs -Pids @{} -Events @() -ExitCodes @{} -Instances 2 -Dirs $dirs -Since $past
        $r.Status | Should -Be 'PASS'
        $r.Count | Should -Be 2
        $r.Evidence | Should -BeLike '*commands_1.log*'
        (Test-AutoCheck -Check $files -Logs $logs -Pids @{} -Events @() -ExitCodes @{} -Instances 2 -Dirs $dirs -Since (Get-Date).AddMinutes(5)).Status | Should -Be 'FAIL'

        $sav = [pscustomobject]@{ id = 'S'; type = 'file'; dir = 'userdata'; sub = 'save'; recurse = $true; glob = 'mf3_autosave_*.sav'; nonempty = $true }
        (Test-AutoCheck -Check $sav -Logs $logs -Pids @{} -Events @() -ExitCodes @{} -Instances 2 -Dirs $dirs -Since $past).Status | Should -Be 'PASS'
        $gone = Test-AutoCheck -Check $sav -Logs $logs -Pids @{} -Events @() -ExitCodes @{} -Instances 2 -Dirs @{ UserData = (Join-Path $root 'nie_ma'); Mf3 = $mf3 }
        $gone.Status | Should -Be 'FAIL'
        $gone.Evidence | Should -BeLike 'brak folderu*'
    }
}

Describe 'Resolve-AutoConfigEntry i Find-AutoSaveFile' {
    It 'replaces {SAVE_PATH} and drops the entry (with a warning) when there is no save file' {
        (Resolve-AutoConfigEntry -Entry @('a=1', 'sync_save={SAVE_PATH}') -SavePath 'C:\x y\s.sav') -join '|' | Should -Be 'a=1|sync_save=C:\x y\s.sav'
        @(Resolve-AutoConfigEntry -Entry @('a=1', 'sync_save={SAVE_PATH}') -SavePath '').Count | Should -Be 1
    }

    It 'finds the newest <name>.sav under <UserDataDir>/save, with or without the extension' {
        $root = Join-Path $TestDrive ([guid]::NewGuid().ToString('N'))
        $sub = Join-Path $root 'save/sub'
        New-Item -ItemType Directory -Force -Path $sub | Out-Null
        Set-Content -LiteralPath (Join-Path $sub 'Kopia.sav') -Value 'a'
        Find-AutoSaveFile -UserDataDir $root -Name 'Kopia' | Should -BeLike '*Kopia.sav'
        Find-AutoSaveFile -UserDataDir $root -Name 'Kopia.sav' | Should -BeLike '*Kopia.sav'
        Find-AutoSaveFile -UserDataDir $root -Name 'Inna' | Should -Be ''
        Find-AutoSaveFile -UserDataDir $root -Name '' | Should -Be ''
        Find-AutoSaveFile -UserDataDir (Join-Path $root 'nie_ma') -Name 'Kopia' | Should -Be ''
    }
}

Describe 'Get-AutoImplicitResult' {
    BeforeAll {
        $script:GoodLines = @(
            'MF3AUTO run=r slot=1 t=0.0 ev=START steps=2 title=x',
            'MF3AUTO run=r slot=1 t=9.0 ev=DONE result=ok failures=0 steps=2 updates=5'
        )
        function Get-Status {
            param($Results, [string]$Id)
            return @($Results | Where-Object { $_.Id -eq $Id })[0].Status
        }
    }

    It 'passes for a clean run' {
        $events = @(Get-AutoMarkerEvent -Line $script:GoodLines)
        $wait = @{ Reason = 'exited'; ElapsedSec = 9; ExitCodes = @{ '1' = 0 }; Dumps = @() }
        $r = @(Get-AutoImplicitResult -Events $events -Wait $wait -Instances 1 -NewCrashFile @())
        Get-AutoVerdict -Result $r | Should -Be 'PASS'
        @($r | Where-Object { $_.Status -ne 'PASS' }).Count | Should -Be 0
    }

    It 'fails when the driver never started' {
        $wait = @{ Reason = 'exited'; ElapsedSec = 9; ExitCodes = @{ '1' = 0 }; Dumps = @() }
        $r = @(Get-AutoImplicitResult -Events @() -Wait $wait -Instances 1 -NewCrashFile @())
        Get-Status $r 'G.start' | Should -Be 'FAIL'
        Get-AutoVerdict -Result $r | Should -Be 'FAIL'
        $r2 = @(Get-AutoImplicitResult -Events @() -Wait $wait -Instances 2 -NewCrashFile @())
        Get-Status $r2 'G.start' | Should -Be 'WARN'
    }

    It 'fails on timeout, hang, bad exit code and crash dumps' {
        $events = @(Get-AutoMarkerEvent -Line $script:GoodLines)
        $hang = @{ Reason = 'hang'; ElapsedSec = 300; ExitCodes = @{}; Dumps = @('x.dmp') }
        Get-Status @(Get-AutoImplicitResult -Events $events -Wait $hang -Instances 1 -NewCrashFile @()) 'G.process' | Should -Be 'FAIL'
        $bad = @{ Reason = 'exited'; ElapsedSec = 9; ExitCodes = @{ '1' = -1073741819 }; Dumps = @() }
        Get-Status @(Get-AutoImplicitResult -Events $events -Wait $bad -Instances 1 -NewCrashFile @()) 'G.process' | Should -Be 'FAIL'
        $ok = @{ Reason = 'exited'; ElapsedSec = 9; ExitCodes = @{ '1' = 0 }; Dumps = @() }
        Get-Status @(Get-AutoImplicitResult -Events $events -Wait $ok -Instances 1 -NewCrashFile @('crash1.dmp')) 'G.crashdump' | Should -Be 'FAIL'
    }

    It 'warns when the driver was restarted by a world reload' {
        $lines = $script:GoodLines + @('MF3AUTO run=r slot=1 t=0.0 ev=RESTART_DETECTED reason=marker')
        $events = @(Get-AutoMarkerEvent -Line $lines)
        $ok = @{ Reason = 'exited'; ElapsedSec = 9; ExitCodes = @{ '1' = 0 }; Dumps = @() }
        Get-Status @(Get-AutoImplicitResult -Events $events -Wait $ok -Instances 1 -NewCrashFile @()) 'G.restart' | Should -Be 'WARN'
    }
}

Describe 'Test-AutoCrashFileName' {
    It 'ignores stdout.txt and the host startup log' {
        Test-AutoCrashFileName -Name 'stdout.txt' | Should -BeFalse
        Test-AutoCrashFileName -Name '3f2a9c1e-5b7d-4e8f-9a01-0123456789ab_1000.txt' | Should -BeFalse
    }

    It 'counts dumps and other files' {
        Test-AutoCrashFileName -Name 'crash1.dmp' | Should -BeTrue
        Test-AutoCrashFileName -Name 'report.txt' | Should -BeTrue
        Test-AutoCrashFileName -Name '3f2a9c1e-5b7d-4e8f-9a01-0123456789ab_1000.dmp' | Should -BeTrue
    }
}

Describe 'mods w scenariuszu' {
    It 'reads plain paths and objects with include' {
        $scenario = '{"mods":["a/b",{"path":"mod/x","include":[{"from":"mod/y","to":"content/y"}]}]}' | ConvertFrom-Json
        $specs = @(Get-AutoModSpec -Scenario $scenario)
        $specs.Count | Should -Be 2
        $specs[0].Path | Should -Be 'a/b'
        @($specs[0].Include).Count | Should -Be 0
        $specs[1].Path | Should -Be 'mod/x'
        $specs[1].Include[0].From | Should -Be 'mod/y'
        $specs[1].Include[0].To | Should -Be 'content/y'
        @(Get-AutoModSpec -Scenario ('{"id":"X"}' | ConvertFrom-Json)).Count | Should -Be 0
    }

    It 'rejects an entry without a path' {
        $bad = '{"id":"X","slots":[{"steps":[{"op":"mark"}]}],"mods":[{"include":[]}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $bad -Source 't' } | Should -Throw '*mods*'
    }

    It 'every B scenario and A3 install the bridge mod with the codec and check that its Lua side runs' {
        foreach ($id in @('B_session', 'B_resync', 'B_desync', 'B_exit', 'A3')) {
            $scenario = Get-Scenario -Id $id
            $specs = @(Get-AutoModSpec -Scenario $scenario)
            @($specs | Where-Object { $_.Path -eq 'mod/mf3_bridge' -and @($_.Include | Where-Object { $_.From -eq 'mod/mf3_codec' }).Count -eq 1 }).Count | Should -Be 1
            @($scenario.checks | Where-Object { $_.id -eq 'L.bridge' }).Count | Should -Be 1
        }
        foreach ($id in @('B_session', 'B_resync', 'B_desync', 'B_exit')) {
            @(Get-AutoModSpec -Scenario (Get-Scenario -Id $id) | Where-Object { $_.Path -eq 'mod/mf3_resync' }).Count | Should -Be 1
        }
    }
}

Describe 'scenarios' {
    It 'all shipped scenarios are valid, with unique ids' {
        $all = @(Get-AutoScenarioList)
        $all.Count | Should -BeGreaterOrEqual 9
        $ids = @($all | ForEach-Object { $_.id })
        @($ids | Select-Object -Unique).Count | Should -Be $ids.Count
        foreach ($scenario in $all) {
            @($scenario.slots).Count | Should -BeGreaterThan 0
            @($scenario.checks).Count | Should -BeGreaterThan 0
        }
    }

    It 'rejects broken scenarios' {
        $noId = '{"slots":[{"steps":[{"op":"mark"}]}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $noId -Source 't' } | Should -Throw '*id*'
        $badOp = '{"id":"X","slots":[{"steps":[{"op":"fly"}]}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $badOp -Source 't' } | Should -Throw '*fly*'
        $badInstances = '{"id":"X","instances":2,"slots":[{"steps":[{"op":"mark"}]}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $badInstances -Source 't' } | Should -Throw '*instances*'
        $dup = '{"id":"X","slots":[{"steps":[{"op":"mark"}]}],"checks":[{"id":"a","type":"log","pattern":"p"},{"id":"a","type":"log","pattern":"p"}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $dup -Source 't' } | Should -Throw '*powt*'
        $badConfig = '{"id":"X","slots":[{"config":["bez_rowna"],"steps":[{"op":"mark"}]}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $badConfig -Source 't' } | Should -Throw '*config*'
    }

    It 'ships the scenarios for PR 38-45 in group C (group B stays as it was)' {
        $all = @(Get-AutoScenarioList)
        $c = @($all | Where-Object { $_.group -eq 'C' } | ForEach-Object { $_.id } | Sort-Object)
        ($c -join ',') | Should -Be 'B_autosave,B_build,B_hash_mismatch,B_hash_off,B_hash_ok,B_hash_save,B_logs'
        foreach ($id in $c) { @((Get-Scenario -Id $id).slots).Count | Should -Be 2 }
        @($all | Where-Object { $_.group -eq 'B' }).Count | Should -Be 4
    }

    It 'the handshake scenarios take the save path from -Save, and the build scenario uses the build step with stage_match=latest' {
        foreach ($id in 'B_hash_ok', 'B_hash_mismatch', 'B_hash_save', 'B_hash_off') {
            ((Get-Scenario -Id $id).slots | ForEach-Object { $_.config }) -join ' ' | Should -BeLike '*sync_save={SAVE_PATH}*'
        }
        $build = Get-Scenario -Id 'B_build'
        (@($build.slots)[0].steps | Where-Object { $_.op -eq 'build' }).Count | Should -BeGreaterThan 0
        foreach ($slot in @($build.slots)) { @($slot.config) | Should -Contain 'stage_match=latest' }
    }

    It 'selects by id, group and all' {
        $all = @(Get-AutoScenarioList)
        @(Select-AutoScenario -All $all -Name @('A1')).Count | Should -Be 1
        @(Select-AutoScenario -All $all -Name @('A')).Count | Should -Be 3
        @(Select-AutoScenario -All $all -Name @('B')).Count | Should -Be 4
        @(Select-AutoScenario -All $all -Name @('C')).Count | Should -Be 7
        @(Select-AutoScenario -All $all -Name @('all')).Count | Should -Be $all.Count
        @(Select-AutoScenario -All $all -Name @('A', 'A1')).Count | Should -Be 3
        { Select-AutoScenario -All $all -Name @('nie_ma') } | Should -Throw '*nie_ma*'
        { Select-AutoScenario -All $all -Name @() } | Should -Throw '*run:*'
    }
}

Describe 'New-AutoStagingMod' {
    It 'creates the mod folder with one driver per slot and injects the save name' {
        $template = [System.IO.File]::ReadAllText($script:TemplatePath, [System.Text.Encoding]::UTF8)
        $scenario = Get-Scenario -Id 'B_resync'
        $root = Join-Path $TestDrive 'stage1'
        $mod = New-AutoStagingMod -Root $root -Template $template -Scenario $scenario -RunId 'T1' -Save 'MojaKopia' -TimeoutScale 1.0
        (Split-Path -Leaf $mod) | Should -Be 'mf3_auto_1'
        Join-Path $mod 'mod.json' | Should -Exist
        Join-Path $mod '_metadata/modinfo.json' | Should -Exist
        Join-Path $mod 'content/mod.script.lua' | Should -Exist
        $s1 = [System.IO.File]::ReadAllText((Join-Path $mod 'content/mf3_auto_s1.lua'))
        $s2 = [System.IO.File]::ReadAllText((Join-Path $mod 'content/mf3_auto_s2.lua'))
        $s1.Contains('["run_id"] = "T1"') | Should -BeTrue
        $s1.Contains('["slot"] = 1') | Should -BeTrue
        $s2.Contains('["slot"] = 2') | Should -BeTrue
        $s1.Contains('["name"] = "MojaKopia"') | Should -BeTrue
        $s1.Contains('--[[MF3_AUTO_SCENARIO_BEGIN]] nil') | Should -BeFalse
    }

    It 'leaves load_save without a name when no save is given' {
        $template = [System.IO.File]::ReadAllText($script:TemplatePath, [System.Text.Encoding]::UTF8)
        $scenario = Get-Scenario -Id 'smoke'
        $mod = New-AutoStagingMod -Root (Join-Path $TestDrive 'stage2') -Template $template -Scenario $scenario -RunId 'T2' -Save '' -TimeoutScale 1.0
        $s1 = [System.IO.File]::ReadAllText((Join-Path $mod 'content/mf3_auto_s1.lua'))
        $s1.Contains('["name"] = "MojaKopia"') | Should -BeFalse
        $s1.Contains('["op"] = "load_save"') | Should -BeTrue
    }

    It 'scales the internal limit with TimeoutScale' {
        $scenario = Get-Scenario -Id 'smoke'
        $table = New-AutoSlotScenario -Scenario $scenario -SlotNumber 1 -RunId 'T' -Save '' -TimeoutScale 2.0
        $table['max_total_sec'] | Should -Be 820
    }
}

Describe 'Format-AutoReport' {
    It 'renders the table and the manual section' {
        $scenario = [pscustomobject]@{ id = 'X'; title = 'Tytul' }
        $result = @(
            [pscustomobject]@{ Id = 'a'; Title = 'ok'; Status = 'PASS'; Count = 1; Evidence = 'e|1'; Note = '' },
            [pscustomobject]@{ Id = 'b'; Title = 'zle'; Status = 'FAIL'; Count = 0; Evidence = ''; Note = 'uwaga' }
        )
        $wait = @{ Reason = 'exited'; ElapsedSec = 12 }
        $text = Format-AutoReport -Scenario $scenario -Result $result -Wait $wait -Verdict 'FAIL' -Save 'S' -Manual @('klik') -Started '2026-01-01T00:00:00'
        $text | Should -BeLike '*Werdykt: FAIL*1 PASS, 1 FAIL*'
        $text | Should -BeLike '*| a | PASS |*'
        $text | Should -BeLike '*e\|1*'
        $text | Should -BeLike '*- klik*'
    }
}

Describe 'Invoke-AutoScenario (podstawiony start gry)' {
    BeforeEach {
        $script:Fx = New-AutoFixture
        $script:Template = [System.IO.File]::ReadAllText($script:TemplatePath, [System.Text.Encoding]::UTF8)
        $script:StdoutText = @()
        $script:WaitResult = @{ Reason = 'exited'; ElapsedSec = 12; ExitCodes = @{ '1' = 0 }; Dumps = @() }
        Mock Start-AutoInstance {
            $dir = Join-Path $script:AutoFx.User 'crash_dump'
            New-Item -ItemType Directory -Force -Path $dir | Out-Null
            [System.IO.File]::WriteAllText((Join-Path $dir 'stdout.txt'), (($script:StdoutText -join "`r`n") + "`r`n"))
            return [pscustomobject]@{ Id = 4242; HasExited = $true; ExitCode = 0 }
        }
        Mock Wait-AutoRun { return $script:WaitResult }
        # atrapa korzenia repo z modami (na gałęzi bez PR 24 folderów mod/mf3_bridge i mod/mf3_resync nie ma)
        $script:FakeRepo = Join-Path $script:Fx.Root 'repo'
        foreach ($name in @('mf3_bridge', 'mf3_resync')) {
            New-Item -ItemType Directory -Force -Path (Join-Path $script:FakeRepo "mod/$name/content") | Out-Null
            Set-Content -LiteralPath (Join-Path $script:FakeRepo "mod/$name/mod.json") -Value '{}' -NoNewline
        }
        New-Item -ItemType Directory -Force -Path (Join-Path $script:FakeRepo 'mod/mf3_codec') | Out-Null
        Set-Content -LiteralPath (Join-Path $script:FakeRepo 'mod/mf3_codec/wire.lua') -Value 'wire' -NoNewline
        Mock Get-AutoRoot { return $script:FakeRepo }
    }

    It 'gives PASS for a clean smoke run and writes report, result.json and driver.txt' {
        $script:StdoutText = @(
            'MF3AUTO run=r slot=1 t=0.0 ev=START steps=10 title=x',
            'MF3AUTO run=r slot=1 t=2.0 ev=EVENT name=ready n=2 a=string b=string c=nil',
            'MF3AUTO run=r slot=1 t=2.1 ev=LOAD how=byName ok=true err=-',
            'MF3AUTO run=r slot=1 t=17.0 ev=SNAP label=po_15s updateCount=900 tickCount=905 updates=300',
            'MF3AUTO run=r slot=1 t=18.0 ev=SPEED speed=2 ok=true err=-',
            'MF3AUTO run=r slot=1 t=24.0 ev=SPEED speed=1 ok=true err=-',
            'MF3AUTO run=r slot=1 t=26.0 ev=QUIT reason=scenario',
            'MF3AUTO run=r slot=1 t=26.0 ev=DONE result=ok failures=0 steps=10 updates=700'
        )
        $ctx = Resolve-Option -Raw @{ Command = 'run'; GameDir = $script:Fx.Game; UserDataDir = $script:Fx.User }
        $opt = New-AutoOpt -Fx $script:Fx
        $runDir = Join-Path $script:Fx.Root 'out/run1'
        $outcome = Invoke-AutoScenario -Scenario (Get-Scenario -Id 'smoke') -Ctx $ctx -Opt $opt -RunDir $runDir -Template $script:Template
        $outcome.Verdict | Should -Be 'PASS'
        Join-Path $runDir 'smoke/report.md' | Should -Exist
        Join-Path $runDir 'smoke/result.json' | Should -Exist
        Join-Path $runDir 'smoke/driver.txt' | Should -Exist
        Join-Path $runDir 'smoke/logs/stdout.txt' | Should -Exist
        $json = [System.IO.File]::ReadAllText((Join-Path $runDir 'smoke/result.json')) | ConvertFrom-Json
        $json.verdict | Should -Be 'PASS'
        Join-Path $script:Fx.User 'mods/mf3_auto_1/content/mf3_auto_s1.lua' | Should -Exist
        Join-Path $script:Fx.User 'mf3/dev/auto_slot1.txt' | Should -Exist
        Should -Invoke Start-AutoInstance -Times 1 -Exactly -ParameterFilter { $ScriptUri -eq 'mf3_auto_1::/mf3_auto_s1.lua' -and $ConfigPath -like '*auto_slot1.txt' }
    }

    It 'gives FAIL when the driver did not start and when the game hung' {
        $script:StdoutText = @('some game line')
        $script:WaitResult = @{ Reason = 'hang'; ElapsedSec = 300; ExitCodes = @{}; Dumps = @('hang_slot1.dmp') }
        $ctx = Resolve-Option -Raw @{ Command = 'run'; GameDir = $script:Fx.Game; UserDataDir = $script:Fx.User }
        $opt = New-AutoOpt -Fx $script:Fx
        $runDir = Join-Path $script:Fx.Root 'out/run2'
        $outcome = Invoke-AutoScenario -Scenario (Get-Scenario -Id 'smoke') -Ctx $ctx -Opt $opt -RunDir $runDir -Template $script:Template
        $outcome.Verdict | Should -Be 'FAIL'
        $report = [System.IO.File]::ReadAllText((Join-Path $runDir 'smoke/report.md'))
        $report | Should -BeLike '*G.start | FAIL*'
        $report | Should -BeLike '*G.process | FAIL*'
    }

    It 'starts two instances with separate configs and scripts for a two-instance scenario' {
        $script:StdoutText = @('x')
        $script:WaitResult = @{ Reason = 'exited'; ElapsedSec = 5; ExitCodes = @{ '1' = 0; '2' = 0 }; Dumps = @() }
        $ctx = Resolve-Option -Raw @{ Command = 'run'; GameDir = $script:Fx.Game; UserDataDir = $script:Fx.User }
        $opt = New-AutoOpt -Fx $script:Fx -Extra @{ Scenario = @('B_resync') }
        $runDir = Join-Path $script:Fx.Root 'out/run3'
        Invoke-AutoScenario -Scenario (Get-Scenario -Id 'B_resync') -Ctx $ctx -Opt $opt -RunDir $runDir -Template $script:Template | Out-Null
        Should -Invoke Start-AutoInstance -Times 2 -Exactly
        Should -Invoke Start-AutoInstance -Times 1 -Exactly -ParameterFilter { $ScriptUri -eq 'mf3_auto_1::/mf3_auto_s2.lua' -and $ConfigPath -like '*auto_slot2.txt' }
        $join = [System.IO.File]::ReadAllText((Join-Path $script:Fx.User 'mf3/dev/auto_slot2.txt'))
        $join | Should -BeLike '*sync=join*'
        $host1 = [System.IO.File]::ReadAllText((Join-Path $script:Fx.User 'mf3/dev/auto_slot1.txt'))
        $host1 | Should -BeLike '*sync=host*'
    }

    It 'installs the extra mods with the codec inside mf3_bridge' {
        $script:StdoutText = @('x')
        $script:WaitResult = @{ Reason = 'exited'; ElapsedSec = 5; ExitCodes = @{ '1' = 0; '2' = 0 }; Dumps = @() }
        $ctx = Resolve-Option -Raw @{ Command = 'run'; GameDir = $script:Fx.Game; UserDataDir = $script:Fx.User }
        $opt = New-AutoOpt -Fx $script:Fx -Extra @{ Scenario = @('B_resync') }
        $runDir = Join-Path $script:Fx.Root 'out/run4'
        Invoke-AutoScenario -Scenario (Get-Scenario -Id 'B_resync') -Ctx $ctx -Opt $opt -RunDir $runDir -Template $script:Template | Out-Null
        Join-Path $script:Fx.User 'mods/mf3_bridge/content/mf3_codec/wire.lua' | Should -Exist
        Join-Path $script:Fx.User 'mods/mf3_resync/mod.json' | Should -Exist
        Join-Path $script:Fx.User 'mods/mf3_auto_1/content/mf3_auto_s2.lua' | Should -Exist
    }

    It 'skips a scenario whose mod is missing instead of running it' {
        $scenario = '{"id":"X","title":"t","slots":[{"steps":[{"op":"mark"}]}],"mods":["no/such/mod"],"checks":[]}' | ConvertFrom-Json
        $ctx = Resolve-Option -Raw @{ Command = 'run'; GameDir = $script:Fx.Game; UserDataDir = $script:Fx.User }
        $opt = New-AutoOpt -Fx $script:Fx
        $outcome = Invoke-AutoScenario -Scenario $scenario -Ctx $ctx -Opt $opt -RunDir (Join-Path $script:Fx.Root 'out/run5') -Template $script:Template
        $outcome.Verdict | Should -Be 'SKIP'
        $outcome.Title | Should -BeLike '*no/such/mod*'
        Should -Invoke Start-AutoInstance -Times 0 -Exactly
    }

    It 'does not count the host startup log as a crash artifact' {
        $script:StdoutText = @(
            'MF3AUTO run=r slot=1 t=0.0 ev=START steps=1 title=x',
            'MF3AUTO run=r slot=1 t=1.0 ev=DONE result=ok failures=0 steps=1 updates=1'
        )
        $ctx = Resolve-Option -Raw @{ Command = 'run'; GameDir = $script:Fx.Game; UserDataDir = $script:Fx.User }
        $opt = New-AutoOpt -Fx $script:Fx
        Mock Start-AutoInstance {
            $dir = Join-Path $script:AutoFx.User 'crash_dump'
            New-Item -ItemType Directory -Force -Path $dir | Out-Null
            [System.IO.File]::WriteAllText((Join-Path $dir 'stdout.txt'), (($script:StdoutText -join "`r`n") + "`r`n"))
            [System.IO.File]::WriteAllText((Join-Path $dir '3f2a9c1e-5b7d-4e8f-9a01-0123456789ab_1000.txt'), 'startup')
            return [pscustomobject]@{ Id = 4242; HasExited = $true; ExitCode = 0 }
        }
        $outcome = Invoke-AutoScenario -Scenario (Get-Scenario -Id 'smoke') -Ctx $ctx -Opt $opt -RunDir (Join-Path $script:Fx.Root 'out/run6') -Template $script:Template
        @($outcome.Result | Where-Object { $_.Id -eq 'G.crashdump' })[0].Status | Should -Be 'PASS'
    }
}

Describe 'Invoke-AutoScenario: {SAVE_PATH} i punkty file/common' {
    BeforeEach {
        $script:Fx = New-AutoFixture
        $script:Template = [System.IO.File]::ReadAllText($script:TemplatePath, [System.Text.Encoding]::UTF8)
        $script:StdoutText = @('x')
        Mock Start-AutoInstance {
            $dir = Join-Path $script:AutoFx.User 'crash_dump'
            New-Item -ItemType Directory -Force -Path $dir | Out-Null
            [System.IO.File]::WriteAllText((Join-Path $dir 'stdout.txt'), (($script:StdoutText -join "`r`n") + "`r`n"))
            return [pscustomobject]@{ Id = 4242; HasExited = $true; ExitCode = 0 }
        }
        Mock Wait-AutoRun { return @{ Reason = 'exited'; ElapsedSec = 5; ExitCodes = @{ '1' = 0; '2' = 0 }; Dumps = @() } }
    }

    It 'writes the resolved sync_save into the config of the slot that asks for it' {
        $saveDir = Join-Path $script:Fx.User 'save'
        New-Item -ItemType Directory -Force -Path $saveDir | Out-Null
        Set-Content -LiteralPath (Join-Path $saveDir 'MojaKopia.sav') -Value 'sav'
        $ctx = Resolve-Option -Raw @{ Command = 'run'; GameDir = $script:Fx.Game; UserDataDir = $script:Fx.User }
        $opt = New-AutoOpt -Fx $script:Fx -Extra @{ Scenario = @('B_hash_save') }
        Invoke-AutoScenario -Scenario (Get-Scenario -Id 'B_hash_save') -Ctx $ctx -Opt $opt -RunDir (Join-Path $script:Fx.Root 'out/h1') -Template $script:Template | Out-Null
        $host1 = [System.IO.File]::ReadAllText((Join-Path $script:Fx.User 'mf3/dev/auto_slot1.txt'))
        $host1 | Should -BeLike '*sync_save=*MojaKopia.sav*'
        $join = [System.IO.File]::ReadAllText((Join-Path $script:Fx.User 'mf3/dev/auto_slot2.txt'))
        $join | Should -Not -BeLike '*sync_save*'
    }

    It 'leaves sync_save out when the save file is not found' {
        $ctx = Resolve-Option -Raw @{ Command = 'run'; GameDir = $script:Fx.Game; UserDataDir = $script:Fx.User }
        $opt = New-AutoOpt -Fx $script:Fx -Extra @{ Scenario = @('B_hash_ok') }
        Invoke-AutoScenario -Scenario (Get-Scenario -Id 'B_hash_ok') -Ctx $ctx -Opt $opt -RunDir (Join-Path $script:Fx.Root 'out/h2') -Template $script:Template | Out-Null
        [System.IO.File]::ReadAllText((Join-Path $script:Fx.User 'mf3/dev/auto_slot1.txt')) | Should -Not -BeLike '*sync_save*'
    }
}

Describe 'Invoke-Mf3Auto' {
    It 'list prints scenarios and returns 0' {
        Invoke-Mf3Auto -Opt @{ Command = 'list' } | Should -Be 0
        Should -Invoke Write-Host -ParameterFilter { "$Object" -like '*A1*' }
    }

    It 'run -DryRun plans but starts nothing and installs nothing' {
        $fx = New-AutoFixture
        Mock Start-AutoInstance { throw 'nie powinno startowac' }
        $opt = New-AutoOpt -Fx $fx -Extra @{ DryRun = $true; Scenario = @('smoke') }
        $code = @(Invoke-Mf3Auto -Opt $opt)[-1]
        $code | Should -Be 0
        Should -Invoke Start-AutoInstance -Times 0 -Exactly
        Join-Path $fx.User 'mods/mf3_auto_1' | Should -Not -Exist
    }
}

Describe 'Test-AutoCrashFileName (nazwy z rundy 2026-12-04)' {
    It 'ignores every startup/lock log the game wrote during the round, never a real crash trace' {
        # nazwy: <uuid>_<nr>.txt z folderu crash_dump (tylko kształt, syntetyczne uuid)
        foreach ($n in @(1000, 2002, 3004, 4006, 5008)) {
            Test-AutoCrashFileName -Name "aaaaaaaa-0000-4000-8000-000000000001_$n.txt" | Should -BeFalse
        }
        Test-AutoCrashFileName -Name 'BBBBBBBB-0000-4000-8000-000000000002_1000.txt' | Should -BeFalse
        Test-AutoCrashFileName -Name 'aaaaaaaa-0000-4000-8000-000000000001.dmp' | Should -BeTrue
        Test-AutoCrashFileName -Name 'aaaaaaaa-0000-4000-8000-000000000001_5.json' | Should -BeTrue
        Test-AutoCrashFileName -Name 'aaaaaaaa-0000-4000-8000-000000000001_1005.json' | Should -BeTrue
        Test-AutoCrashFileName -Name 'error.json' | Should -BeTrue
    }
}

Describe 'Get-AutoMarkerEvent (przeplecione linie wspolnego stdout.txt)' {
    It 'finds a marker after a cut game line' {
        $e = @(Get-AutoMarkerEvent -Line @('[2026-12-04 20:51:2MF3AUTO run=r slot=2 t=20.1 ev=HB step=2 updates=560 uc=n/a'))
        $e.Count | Should -Be 1
        $e[0].Slot | Should -Be 2
        $e[0].Ev | Should -Be 'HB'
        $e[0].Fields['step'] | Should -Be '2'
    }

    It 'splits a line with two markers and keeps the segments apart' {
        $e = @(Get-AutoMarkerEvent -Line @('MF3AUTO run=r slot=2 t=203.5 ev=MARK label=B2_joiMF3AUTO run=r slot=1 t=212.3 ev=HB step=23 updates=7374'))
        $e.Count | Should -Be 2
        $e[0].Slot | Should -Be 2
        $e[0].Raw | Should -Not -BeLike '*slot=1*'
        $e[0].Truncated | Should -BeTrue
        $e[1].Slot | Should -Be 1
        $e[1].Fields['step'] | Should -Be '23'
        $e[1].Truncated | Should -BeFalse
    }

    It 'drops an incomplete head and recovers the whole marker after it' {
        $e = @(Get-AutoMarkerEvent -Line @('MF3AUTO run=r slot=2 t=MF3AUTO run=r slot=1 t=46.9 ev=SPEED speed=2 ok=true err=-'))
        $e.Count | Should -Be 1
        $e[0].Slot | Should -Be 1
        $e[0].Rest | Should -Be 'speed=2 ok=true err=-'
        @(Get-AutoMarkerEvent -Line @('MF3AUTOMF3AUTO run=r slot=2 t=126.5 ev=HB step=7')).Count | Should -Be 1
    }

    It 'does not let a slot-2 segment match a pattern that belongs to slot 1' {
        $lines = @('MF3AUTO run=r slot=2 t=5.0 ev=SPEED speed=1MF3AUTO run=r slot=1 t=6.0 ev=SPEED speed=2 ok=true err=-')
        $events = @(Get-AutoMarkerEvent -Line $lines)
        $check = [pscustomobject]@{ id = 'X'; type = 'driver'; ev = 'SPEED'; match = 'ok=true'; slot = 2 }
        $r = Test-AutoCheck -Check $check -Logs @{ 'stdout.txt' = $lines } -Pids @{} -Events $events -ExitCodes @{} -Instances 1
        $r.Count | Should -Be 0
    }
}

Describe 'Merge-AutoMarkerEvent' {
    It 'merges captures taken at different moments, prefers the complete segment and orders by time' {
        $first = @(Get-AutoMarkerEvent -Line @('MF3AUTO run=r slot=1 t=9.0 ev=SAVE_CB ok=true', 'MF3AUTO run=r slot=1 t=3.0 ev=MARK label=aMF3AUTO run=r slot=2 t=3.5 ev=HB step=1'))
        $second = @(Get-AutoMarkerEvent -Line @('MF3AUTO run=r slot=1 t=3.0 ev=MARK label=abc', 'MF3AUTO run=r slot=1 t=9.0 ev=SAVE_CB ok=true'))
        $m = @(Merge-AutoMarkerEvent -Event ($first + $second))
        $m.Count | Should -Be 3
        $m[0].Ev | Should -Be 'MARK'
        $m[0].Rest | Should -Be 'label=abc'
        $m[0].Truncated | Should -BeFalse
        @($m | Where-Object { $_.Ev -eq 'SAVE_CB' }).Count | Should -Be 1
    }

    It 'Add-AutoMarkerCapture accumulates lines that a later write destroyed' {
        $path = Join-Path $TestDrive 'stdout_capture.txt'
        Set-Content -LiteralPath $path -Value 'MF3AUTO run=r slot=1 t=1.0 ev=SPEED speed=2 ok=true err=-'
        $table = @{}
        Add-AutoMarkerCapture -Table $table -Path $path
        Set-Content -LiteralPath $path -Value 'MF3AUTO run=r slot=2 t=1.5 ev=HB step=1'
        Add-AutoMarkerCapture -Table $table -Path $path
        $m = @(Merge-AutoMarkerEvent -Event @($table.Values))
        $m.Count | Should -Be 2
        @($m | Where-Object { $_.Ev -eq 'SPEED' -and $_.Slot -eq 1 }).Count | Should -Be 1
    }
}

Describe 'A3: L.bridge_alive u samotnego hosta' {
    It 'passes on lines a lone host really writes and the B scenarios still require gui_hb' {
        $check = @((Get-Scenario -Id 'A3').checks | Where-Object { $_.id -eq 'L.bridge_alive' })[0]
        $lone = @(
            '2026-01-01T00:00:00.000Z pid=11 lua bridge ACTIVE: os.getenv IPC sites=1',
            '2026-01-01T00:00:01.000Z pid=11 sync: host listening on port 27150'
        )
        $logs = @{ 'stdout.txt' = @('MF3BRIDGE connected proto=bridge_v1'); 'bridge.log' = $lone; 'commands.log' = @() }
        $r = Test-AutoCheck -Check $check -Logs $logs -Pids @{ '1' = '11' } -Events @() -ExitCodes @{} -Instances 1
        $r.Status | Should -Be 'PASS'
        $none = @{ 'stdout.txt' = @(); 'bridge.log' = @('2026-01-01T00:00:01.000Z pid=11 sync: host listening on port 27150'); 'commands.log' = @() }
        (Test-AutoCheck -Check $check -Logs $none -Pids @{ '1' = '11' } -Events @() -ExitCodes @{} -Instances 1).Status | Should -Be 'FAIL'
        foreach ($id in @('B_session', 'B_resync', 'B_desync', 'B_exit')) {
            $b = @((Get-Scenario -Id $id).checks | Where-Object { $_.id -eq 'L.bridge_alive' })[0]
            $b.pattern | Should -BeLike '*gui_hb=*'
            $b.slot | Should -Be 'all'
        }
    }
}

Describe 'Dowody w raporcie (plik:linia)' {
    BeforeAll {
        $script:EvLogs = @{
            'stdout.txt' = @()
            'bridge.log' = @(
                't pid=1 start', 't pid=1 sync: host listening', 't pid=1 sync: STOPPED a', 't pid=1 x',
                't pid=1 sync: STOPPED b', 't pid=1 sync: STOPPED c', 't pid=1 sync: STOPPED d'
            )
            'commands.log' = @()
        }
    }

    It 'gives up to three evidence lines with file and line number for a hit' {
        $check = [pscustomobject]@{ id = 'X'; type = 'log'; file = 'bridge.log'; pattern = 'STOPPED'; max = 0 }
        $r = Test-AutoCheck -Check $check -Logs $script:EvLogs -Pids @{ '1' = '1' } -Events @() -ExitCodes @{} -Instances 1
        $r.Status | Should -Be 'FAIL'
        @($r.EvidenceLines).Count | Should -Be 3
        $r.EvidenceLines[0] | Should -BeLike 'bridge.log:3: *STOPPED a*'
        $r.EvidenceLines[1] | Should -BeLike 'bridge.log:5: *'
    }

    It 'says what was searched when nothing matched' {
        $check = [pscustomobject]@{ id = 'X'; type = 'log'; file = 'bridge.log'; pattern = 'nie ma takiej' }
        $r = Test-AutoCheck -Check $check -Logs $script:EvLogs -Pids @{ '1' = '1' } -Events @() -ExitCodes @{} -Instances 1
        $r.Status | Should -Be 'FAIL'
        ($r.EvidenceLines -join "`n") | Should -BeLike '*bridge.log*brak trafień*7 linii*'
    }

    It 'prints an evidence section only for FAIL and WARN' {
        $scenario = [pscustomobject]@{ id = 'X'; title = 'T' }
        $result = @(
            [pscustomobject]@{ Id = 'ok'; Title = 'a'; Status = 'PASS'; Count = 1; Evidence = 'e'; EvidenceLines = @('bridge.log:1: dobre'); Note = '' },
            [pscustomobject]@{ Id = 'zle'; Title = 'b'; Status = 'FAIL'; Count = 1; Evidence = 'e'; EvidenceLines = @('bridge.log:3: zla linia', 'bridge.log:5: druga'); Note = '' }
        )
        $text = Format-AutoReport -Scenario $scenario -Result $result -Wait @{ Reason = 'exited'; ElapsedSec = 1 } -Verdict 'FAIL' -Save '' -Manual @() -Started 's'
        $text | Should -BeLike '*## Dowody*'
        $text | Should -BeLike '*bridge.log:3: zla linia*'
        $text | Should -Not -BeLike '*dobre*'
    }
}

Describe 'R.abort_reason' {
    BeforeAll {
        $script:AbortCheck = [pscustomobject]@{ id = 'R.abort_reason'; type = 'abort'; title = 'przyczyna przerwania resyncu' }
        $script:AbortLogs = {
            param([string[]]$Lines)
            return @{ 'stdout.txt' = @(); 'bridge.log' = $Lines; 'commands.log' = @() }
        }
    }

    It 'is INFO when the log has no abort or provider failure' {
        $logs = & $script:AbortLogs @('t pid=1 sync: host resync started tid=1')
        $r = Test-AutoCheck -Check $script:AbortCheck -Logs $logs -Pids @{} -Events @() -ExitCodes @{} -Instances 2
        $r.Status | Should -Be 'INFO'
    }

    It 'is WARN with the reason and the provider detail' {
        $logs = & $script:AbortLogs @(
            't pid=1 resync provider: poll_capture FAILED tid=3 stage=saving err=bad_value detail=disk_full path=mf3_resync_77_3.sav',
            't pid=1 sync: host resync ABORTED tid=3 attempt=1 retry=1 reason=ResyncFailed(7)',
            't pid=1 sync: host resync client failed tid=3 client=2 reason=ResyncTimeout(8)',
            't pid=2 sync: client resync FAILED tid=3 reason=ResyncHashMismatch(9)'
        )
        $r = Test-AutoCheck -Check $script:AbortCheck -Logs $logs -Pids @{} -Events @() -ExitCodes @{} -Instances 2
        $r.Status | Should -Be 'WARN'
        $r.Evidence | Should -BeLike '*ResyncFailed*'
        $r.Evidence | Should -BeLike '*ResyncTimeout*'
        $r.Evidence | Should -BeLike '*ResyncHashMismatch*'
        $r.Evidence | Should -BeLike '*poll_capture*detail=disk_full*'
        @($r.EvidenceLines).Count | Should -Be 4
        $r.EvidenceLines[0] | Should -BeLike 'bridge.log:1: *poll_capture FAILED*'
    }

    It 'is declared in B_resync and B_desync and accepted by the scenario validator' {
        foreach ($id in @('B_resync', 'B_desync')) {
            @((Get-Scenario -Id $id).checks | Where-Object { $_.id -eq 'R.abort_reason' -and $_.type -eq 'abort' }).Count | Should -Be 1
        }
    }
}

Describe 'Get-AutoCrashReport (przypisanie plików do instancji testowych)' {
    BeforeAll {
        $script:TestUuid = 'aaaaaaaa-0000-4000-8000-0000000000a1'
        $script:OwnUuid = 'bbbbbbbb-0000-4000-8000-0000000000b2'
        $script:Since = (Get-Date).AddMinutes(-1)
        function New-CrashDir {
            $dir = Join-Path $TestDrive ('cd' + [guid]::NewGuid().ToString('N'))
            New-Item -ItemType Directory -Force -Path $dir | Out-Null
            return $dir
        }
        # Started: czas startu sesji gry (sessionInfo.started, UTC) względem początku scenariusza
        function Set-CrashJson {
            param([string]$Dir, [string]$Name, [string]$Type, [int]$Count, [string]$Uid, [string]$Minidump = '', [int]$StartedMinutesAgo = 0)
            $started = ''
            if ($StartedMinutesAgo -ne 0) { $started = '"started": "' + (Get-Date).ToUniversalTime().AddMinutes(-$StartedMinutesAgo).ToString('yyyy-MM-dd HH:mm:ss') + 'Z", ' }
            $body = '{ "appInfo": { "language": "xx" }, "errorInfo": { "count": ' + $Count + ', "dumpFile": "", "minidumpId": "' + $Minidump +
                '", "type": "' + $Type + '" }, "gameInfo": { "inGame": false }, "sessionInfo": { ' + $started + '"uid": "' + $Uid + '" } }'
            [System.IO.File]::WriteAllText((Join-Path $Dir $Name), $body)
        }
        function Set-OldFile {
            param([string]$Dir, [string]$Name)
            $path = Join-Path $Dir $Name
            [System.IO.File]::WriteAllText($path, 'x')
            [System.IO.File]::SetLastWriteTime($path, (Get-Date).AddHours(-5))
            [System.IO.File]::SetCreationTime($path, (Get-Date).AddHours(-5))
        }
        function Get-CrashCtx { param([string]$Dir) return @{ Layout = @{ StdoutPath = (Join-Path $Dir 'stdout.txt') } } }
    }

    It 'classifies error.json by content: ping with count 0 is not a crash' {
        $dir = New-CrashDir
        Set-CrashJson -Dir $dir -Name 'error.json' -Type 'ping' -Count 0 -Uid $script:OwnUuid
        $r = Get-AutoCrashReport -Ctx (Get-CrashCtx $dir) -Since $script:Since -OtherGameRunning $false
        @($r.Crash).Count | Should -Be 0
        @($r.Unattributed).Count | Should -Be 0
    }

    It 'counts a new crash of an unknown session as a crash when no other game runs (no start-time txt needed)' {
        $dir = New-CrashDir
        # w crash_dump jest tylko cudzy log startowy (uuid POPRZEDNIEJ sesji) i json awarii sesji testowej
        [System.IO.File]::WriteAllText((Join-Path $dir "$($script:OwnUuid)_1000.txt"), 'start')
        Set-CrashJson -Dir $dir -Name "$($script:TestUuid)_3.json" -Type 'crash' -Count 1 -Uid $script:TestUuid -StartedMinutesAgo 0
        Set-CrashJson -Dir $dir -Name 'error.json' -Type 'crash' -Count 1 -Uid $script:TestUuid
        $r = Get-AutoCrashReport -Ctx (Get-CrashCtx $dir) -Since $script:Since -OtherGameRunning $false
        @($r.Crash) | Should -Contain "$($script:TestUuid)_3.json"
        @($r.Crash) | Should -Contain 'error.json'
        @($r.Unattributed).Count | Should -Be 0
    }

    It 'with another game running: a session older than the run is foreign, a newer unknown one is a WARN, a known test uuid is a crash' {
        $dir = New-CrashDir
        Set-CrashJson -Dir $dir -Name "$($script:OwnUuid)_3.json" -Type 'crash' -Count 1 -Uid $script:OwnUuid -StartedMinutesAgo 120
        Set-CrashJson -Dir $dir -Name 'cccccccc-0000-4000-8000-0000000000c3_3.json' -Type 'crash' -Count 1 -Uid 'cccccccc-0000-4000-8000-0000000000c3'
        $r = Get-AutoCrashReport -Ctx (Get-CrashCtx $dir) -Since $script:Since -OtherGameRunning $true
        @($r.Crash).Count | Should -Be 0
        @($r.Unattributed) | Should -Be @('cccccccc-0000-4000-8000-0000000000c3_3.json')
        # sesja testowa rozpoznana po własnym <uuid>_<nr>.txt (zapisanym przez obsługę awarii)
        [System.IO.File]::WriteAllText((Join-Path $dir "$($script:TestUuid)_1003.txt"), 'crash log')
        Set-CrashJson -Dir $dir -Name "$($script:TestUuid)_3.json" -Type 'crash' -Count 1 -Uid $script:TestUuid
        $r2 = Get-AutoCrashReport -Ctx (Get-CrashCtx $dir) -Since $script:Since -OtherGameRunning $true
        @($r2.Crash) | Should -Be @("$($script:TestUuid)_3.json")
    }

    It 'with another game running a json without a start time is never ignored' {
        $dir = New-CrashDir
        Set-CrashJson -Dir $dir -Name "$($script:OwnUuid)_3.json" -Type 'crash' -Count 1 -Uid $script:OwnUuid
        $r = Get-AutoCrashReport -Ctx (Get-CrashCtx $dir) -Since $script:Since -OtherGameRunning $true
        @($r.Unattributed) | Should -Be @("$($script:OwnUuid)_3.json")
    }

    It 'ignores files older than the start of the run' {
        $dir = New-CrashDir
        Set-OldFile -Dir $dir -Name "$($script:TestUuid).dmp"
        (Get-AutoCrashReport -Ctx (Get-CrashCtx $dir) -Since $script:Since -OtherGameRunning $false).Crash.Count | Should -Be 0
    }

    It 'attributes a dmp through the session of the json that names it' {
        $dir = New-CrashDir
        $dmp = 'cccccccc-0000-4000-8000-0000000000c3'
        Set-CrashJson -Dir $dir -Name "$($script:OwnUuid)_3.json" -Type 'crash' -Count 1 -Uid $script:OwnUuid -Minidump $dmp -StartedMinutesAgo 120
        [System.IO.File]::WriteAllText((Join-Path $dir "$dmp.dmp"), 'dump')
        $shared = Get-AutoCrashReport -Ctx (Get-CrashCtx $dir) -Since $script:Since -OtherGameRunning $true
        @($shared.Crash).Count | Should -Be 0
        @($shared.Unattributed).Count | Should -Be 0
        $alone = Get-AutoCrashReport -Ctx (Get-CrashCtx $dir) -Since $script:Since -OtherGameRunning $false
        @($alone.Crash) | Should -Contain "$dmp.dmp"
    }

    It 'an unattributable file is a FAIL without another game and a WARN with one' {
        $dir = New-CrashDir
        [System.IO.File]::WriteAllText((Join-Path $dir 'dddddddd-0000-4000-8000-0000000000d4.dmp'), 'dump')
        $alone = Get-AutoCrashReport -Ctx (Get-CrashCtx $dir) -Since $script:Since -OtherGameRunning $false
        @($alone.Crash).Count | Should -Be 1
        @($alone.Unattributed).Count | Should -Be 0
        $shared = Get-AutoCrashReport -Ctx (Get-CrashCtx $dir) -Since $script:Since -OtherGameRunning $true
        @($shared.Crash).Count | Should -Be 0
        @($shared.Unattributed).Count | Should -Be 1
    }

    It 'treats an unparseable error.json as a crash without another game and as unattributable with one' {
        $dir = New-CrashDir
        [System.IO.File]::WriteAllText((Join-Path $dir 'error.json'), '{ not json')
        (Get-AutoCrashReport -Ctx (Get-CrashCtx $dir) -Since $script:Since -OtherGameRunning $false).Crash | Should -Contain 'error.json'
        (Get-AutoCrashReport -Ctx (Get-CrashCtx $dir) -Since $script:Since -OtherGameRunning $true).Unattributed | Should -Contain 'error.json'
    }
It 'G.crashdump: FAIL for a crash, WARN with an explanation for unattributed files, PASS otherwise' {
        $events = @(Get-AutoMarkerEvent -Line @('MF3AUTO run=r slot=1 t=0.0 ev=START steps=1 title=x', 'MF3AUTO run=r slot=1 t=1.0 ev=DONE result=ok failures=0 steps=1 updates=1'))
        $ok = @{ Reason = 'exited'; ElapsedSec = 9; ExitCodes = @{ '1' = 0 }; Dumps = @() }
        $warn = @(Get-AutoImplicitResult -Events $events -Wait $ok -Instances 1 -NewCrashFile @() -UnattributedCrashFile @('x.dmp')) | Where-Object { $_.Id -eq 'G.crashdump' }
        $warn.Status | Should -Be 'WARN'
        $warn.Evidence | Should -BeLike '*x.dmp*'
        $warn.Evidence | Should -BeLike '*inna gra*'
        $fail = @(Get-AutoImplicitResult -Events $events -Wait $ok -Instances 1 -NewCrashFile @('y.dmp') -UnattributedCrashFile @('x.dmp')) | Where-Object { $_.Id -eq 'G.crashdump' }
        $fail.Status | Should -Be 'FAIL'
    }
}

Describe 'Add-AutoMarkerCapture (przyrostowo)' {
    It 'reads only appended complete lines, keeps a partial line until it is finished and survives truncation' {
        $path = Join-Path $TestDrive 'inc.txt'
        $state = @{}
        $table = @{}
        [System.IO.File]::WriteAllText($path, "MF3AUTO run=r slot=1 t=1.0 ev=HB step=1`nMF3AUTO run=r slot=1 t=2.0 ev=HB ste")
        Add-AutoMarkerCapture -Table $table -Path $path -State $state
        @($table.Values).Count | Should -Be 1
        $state.Offset | Should -BeGreaterThan 0
        [System.IO.File]::AppendAllText($path, "p=2`nMF3AUTO run=r slot=2 t=3.0 ev=HB step=3`n")
        Add-AutoMarkerCapture -Table $table -Path $path -State $state
        $m = @(Merge-AutoMarkerEvent -Event @($table.Values))
        $m.Count | Should -Be 3
        $m[1].Rest | Should -Be 'step=2'
        # plik skrócony i zapisany od nowa
        [System.IO.File]::WriteAllText($path, "MF3AUTO run=r slot=1 t=9.0 ev=QUIT reason=x`n")
        Add-AutoMarkerCapture -Table $table -Path $path -State $state
        @($table.Values | Where-Object { $_.Ev -eq 'QUIT' }).Count | Should -Be 1
    }
}
Describe 'Przechwyt linii MF3RESYNC/MF3BRIDGE (zadanie 4b)' {
    It 'keeps whole MF3RESYNC and MF3BRIDGE lines across split reads, without duplicates and in order' {
        $path = Join-Path $TestDrive 'lua_lines.txt'
        $state = @{}
        $table = @{}
        $lines = New-Object System.Collections.Specialized.OrderedDictionary
        [System.IO.File]::WriteAllText($path, "noise`nMF3RESYNC connected proto=1`nMF3BRIDGE hel")
        Add-AutoMarkerCapture -Table $table -Path $path -State $state -LineStore $lines
        @($lines.Keys) | Should -Be @('MF3RESYNC connected proto=1')
        [System.IO.File]::AppendAllText($path, "lo ok`nother`nMF3RESYNC save cb ok=true`n")
        Add-AutoMarkerCapture -Table $table -Path $path -State $state -LineStore $lines
        # pelny odczyt (FullAt) nie powiela linii
        $state['FullAt'] = (Get-Date).AddSeconds(-60)
        Add-AutoMarkerCapture -Table $table -Path $path -State $state -LineStore $lines
        @($lines.Keys) | Should -Be @('MF3RESYNC connected proto=1', 'MF3BRIDGE hello ok', 'MF3RESYNC save cb ok=true')
    }

    It 'Read-AutoLogSet adds captured lines to stdout.txt without doubling lines present in the file' {
        $fx = New-AutoFixture
        $ctx = Resolve-Option -Raw @{ Command = 'run'; GameDir = $fx.Game; UserDataDir = $fx.User }
        New-Item -ItemType Directory -Force -Path (Split-Path $ctx.Layout.StdoutPath) | Out-Null
        [System.IO.File]::WriteAllText($ctx.Layout.StdoutPath, "MF3RESYNC a`nx`n")
        $logs = Read-AutoLogSet -Ctx $ctx -CapturedLine @('MF3RESYNC a', 'MF3RESYNC connected')
        @($logs['stdout.txt'] | Where-Object { $_ -match '^MF3RESYNC' }) | Should -Be @('MF3RESYNC a', 'MF3RESYNC connected')
    }

    It 'a log check on stdout.txt finds a hit that exists only in captured lines' {
        $logs = @{ 'stdout.txt' = @('x', 'MF3RESYNC connected proto=1'); 'bridge.log' = @(); 'commands.log' = @() }
        $check = [pscustomobject]@{ id = 'L.resync'; type = 'log'; file = 'stdout.txt'; pattern = 'MF3RESYNC connected' }
        (Test-AutoCheck -Check $check -Logs $logs -Pids @{} -Events @() -ExitCodes @{} -Instances 2).Status | Should -Be 'PASS'
    }

    It 'two instances: missing stdout.txt hit is WARN with the note, but max (forbidden) and bridge.log stay FAIL' {
        $logs = @{ 'stdout.txt' = @('x'); 'bridge.log' = @(); 'commands.log' = @() }
        $check = [pscustomobject]@{ id = 'L.resync'; type = 'log'; file = 'stdout.txt'; pattern = 'MF3RESYNC connected' }
        $r = Test-AutoCheck -Check $check -Logs $logs -Pids @{} -Events @() -ExitCodes @{} -Instances 2
        $r.Status | Should -Be 'WARN'
        $r.Note | Should -BeLike '*mogą być niepełne*'
        (Test-AutoCheck -Check $check -Logs $logs -Pids @{} -Events @() -ExitCodes @{} -Instances 1).Status | Should -Be 'FAIL'
        $bad = [pscustomobject]@{ id = 'X'; type = 'log'; file = 'stdout.txt'; pattern = 'MF3RESYNC boom'; max = 0 }
        $logs2 = @{ 'stdout.txt' = @('MF3RESYNC boom'); 'bridge.log' = @(); 'commands.log' = @() }
        (Test-AutoCheck -Check $bad -Logs $logs2 -Pids @{} -Events @() -ExitCodes @{} -Instances 2).Status | Should -Be 'FAIL'
        $bridge = [pscustomobject]@{ id = 'X'; type = 'log'; file = 'bridge.log'; pattern = 'nope' }
        (Test-AutoCheck -Check $bridge -Logs $logs -Pids @{} -Events @() -ExitCodes @{} -Instances 2).Status | Should -Be 'FAIL'
    }

    It 'Read-AutoLogSet merges captured lines and Write-AutoCapturedLine writes logs/stdout_captured.txt' {
        $fx = New-AutoFixture
        $script:Fx = $fx
        $ctx = Resolve-Option -Raw @{ Command = 'run'; GameDir = $fx.Game; UserDataDir = $fx.User }
        $dirOut = Join-Path $fx.Root 'cap'
        New-Item -ItemType Directory -Force -Path $dirOut | Out-Null
        $logs = Read-AutoLogSet -Ctx $ctx -CapturedLine @('MF3RESYNC connected')
        $logs['stdout.txt'] | Should -Contain 'MF3RESYNC connected'
        (Get-Command Write-AutoCapturedLine -ErrorAction SilentlyContinue) | Should -Not -BeNullOrEmpty
        Write-AutoCapturedLine -Ctx $ctx -Dir $dirOut -Line @('MF3RESYNC connected', 'MF3BRIDGE x')
        [System.IO.File]::ReadAllText((Join-Path $dirOut 'logs/stdout_captured.txt')) | Should -BeLike '*MF3RESYNC connected*MF3BRIDGE x*'
    }

    It 'captures MF3RESYNC/MF3BRIDGE segments that start mid-row and several markers in one row' {
        $path = Join-Path $TestDrive 'midrow.txt'
        $lines = New-Object System.Collections.Specialized.OrderedDictionary
        [System.IO.File]::WriteAllText($path, "[2026-12-04 23:23:21Z - MESSAGE  - SMF3RESYNC loading save=s1 tid=1 role=client`nfoo MF3BRIDGE hello a=1 MF3RESYNC connected proto=1`nMF3AUTO run=r slot=1 t=1.0 ev=HB step=1 MF3BRIDGE tail x`n")
        Add-AutoMarkerCapture -Table @{} -Path $path -State @{} -LineStore $lines
        @($lines.Keys) | Should -Be @('MF3RESYNC loading save=s1 tid=1 role=client', 'MF3BRIDGE hello a=1', 'MF3RESYNC connected proto=1', 'MF3BRIDGE tail x')
    }

    It 'Wait-AutoRun returns CapturedLines from the shared stdout.txt' {
        $fx = New-AutoFixture
        $ctx = Resolve-Option -Raw @{ Command = 'run'; GameDir = $fx.Game; UserDataDir = $fx.User }
        New-Item -ItemType Directory -Force -Path (Split-Path $ctx.Layout.StdoutPath) | Out-Null
        [System.IO.File]::WriteAllText($ctx.Layout.StdoutPath, "MF3RESYNC connected proto=1`nx`n")
        $inst = @([pscustomobject]@{ Slot = 1; Process = [pscustomobject]@{ HasExited = $true; ExitCode = 0 } })
        $w = Wait-AutoRun -Instances $inst -Ctx $ctx -TimeoutSec 5 -StallSec 5 -DumpDir $fx.Root -MakeDump $false -FullDump $false -PollMs 10
        @($w.CapturedLines) | Should -Be @('MF3RESYNC connected proto=1')
    }
}

Describe 'B_autosave on one PC and the checks of the earlier false PASS (D-93)' {
    It 'gives every instance its own autosave tag and its own file check' {
        $sc = Get-Scenario -Id 'B_autosave'
        @($sc.slots)[0].config | Should -Contain 'autosave_tag=slot1'
        @($sc.slots)[1].config | Should -Contain 'autosave_tag=slot2'
        $files = @($sc.checks | Where-Object { $_.type -eq 'file' })
        $files.Count | Should -Be 2
        ($files | ForEach-Object { $_.glob }) -join ',' | Should -Be 'mf3_autosave_slot1_*.sav,mf3_autosave_slot2_*.sav'
        @($sc.checks | Where-Object { $_.id -eq 'A.requests' }).Count | Should -Be 1
        @($sc.checks | Where-Object { $_.id -eq 'A.silent' }).Count | Should -Be 1
    }

    It 'protects the player autosaves and the pattern list is validated' {
        @((Get-Scenario -Id 'B_autosave').protectSaves) | Should -Contain 'autosave_*'
        $bad = '{"id":"X","protectSaves":["..\\x"],"slots":[{"steps":[{"op":"mark"}]}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $bad -Source 't' } | Should -Throw '*protectSaves*'
    }

    It 'B.rewound and R.rewound catch every way the monitor closes a session before the end' {
        $lines = @(
            't pid=1 sync: STOPPED: world changed (the game counter went backwards); pending commands discarded (world unloaded): 0',
            't pid=1 sync: STOPPED: world changed or exited (counter_unreadable_timeout); pending commands discarded (world unloaded): 0',
            't pid=1 sync: STOPPED: world changed or exited (world_entity_changed); pending commands discarded (world unloaded): 0',
            't pid=1 sync: STOPPED: session halted at tick 5 lane Entities; pending commands released: 0')
        $quiet = @('t pid=1 sync: STOPPED: world changed or exited (explicit_exit); pending commands discarded (world unloaded): 0')
        foreach ($pair in @(@('B_session', 'B.rewound'), @('B_resync', 'R.rewound'))) {
            $check = @((Get-Scenario -Id $pair[0]).checks | Where-Object { $_.id -eq $pair[1] })[0]
            foreach ($line in $lines) {
                $logs = @{ 'bridge.log' = @($line); 'stdout.txt' = @(); 'commands.log' = @() }
                $r = Test-AutoCheck -Check $check -Logs $logs -Pids @{ '1' = '1' } -Events @() -ExitCodes @{} -Instances 1
                $r.Status | Should -Be 'FAIL' -Because $line
            }
            $logs = @{ 'bridge.log' = $quiet; 'stdout.txt' = @(); 'commands.log' = @() }
            (Test-AutoCheck -Check $check -Logs $logs -Pids @{ '1' = '1' } -Events @() -ExitCodes @{} -Instances 1).Status | Should -Be 'PASS'
        }
    }
}

Describe 'Protect-AutoPlayerSave and Restore-AutoPlayerSave' {
    It 'restores the player saves that vanished and leaves the rest alone' {
        $user = Join-Path $TestDrive ([guid]::NewGuid().ToString('N'))
        $saveDir = Join-Path $user 'save'
        New-Item -ItemType Directory -Force -Path (Join-Path $saveDir 'sub') | Out-Null
        Set-Content -LiteralPath (Join-Path $saveDir 'autosave_1.sav') -Value 'one' -NoNewline
        Set-Content -LiteralPath (Join-Path $saveDir 'sub/autosave_2.sav') -Value 'two' -NoNewline
        Set-Content -LiteralPath (Join-Path $saveDir 'manual.sav') -Value 'm' -NoNewline
        $backup = Join-Path $TestDrive ([guid]::NewGuid().ToString('N'))

        $kept = @(Protect-AutoPlayerSave -UserDataDir $user -Glob @('autosave_*') -BackupDir $backup)
        $kept.Count | Should -Be 2

        Remove-Item -LiteralPath (Join-Path $saveDir 'autosave_1.sav')
        Set-Content -LiteralPath (Join-Path $saveDir 'sub/autosave_2.sav') -Value 'changed' -NoNewline
        (Restore-AutoPlayerSave -Kept $kept) | Should -Be 1
        Get-Content -LiteralPath (Join-Path $saveDir 'autosave_1.sav') -Raw | Should -Be 'one'
        Get-Content -LiteralPath (Join-Path $saveDir 'sub/autosave_2.sav') -Raw | Should -Be 'changed'
        Test-Path -LiteralPath (Join-Path $saveDir 'manual.sav') | Should -BeTrue
    }

    It 'does nothing without a save folder' {
        $kept = @(Protect-AutoPlayerSave -UserDataDir (Join-Path $TestDrive 'nowhere') -Glob @('autosave_*') -BackupDir (Join-Path $TestDrive 'b'))
        $kept.Count | Should -Be 0
        (Restore-AutoPlayerSave -Kept @()) | Should -Be 0
    }
}

Describe 'M scenarios and the slot env (menu automation, D-144)' {
    It 'ships the four menu scenarios in group M' {
        $m = @(Get-AutoScenarioList | Where-Object { $_.group -eq 'M' } | ForEach-Object { $_.id } | Sort-Object)
        ($m -join ',') | Should -Be 'M_lobby,M_saves,M_tile,M_ui_probe'
        @((Get-Scenario -Id 'M_lobby').slots).Count | Should -Be 2
        foreach ($id in 'M_tile', 'M_ui_probe', 'M_saves') { @((Get-Scenario -Id $id).slots).Count | Should -Be 1 }
    }

    It 'accepts the new driver ops' {
        foreach ($op in 'probe_saves', 'load_wait_start') {
            (Get-AutoOpName) | Should -Contain $op
        }
        foreach ($id in 'M_saves') {
            @((Get-Scenario -Id $id).slots[0].steps | Where-Object { $_.op -in @('probe_saves', 'load_wait_start') }).Count | Should -Be 1
        }
    }

    It 'checks the tile install and the lobby result in the scenarios' {
        foreach ($id in 'M_tile', 'M_lobby') {
            @((Get-Scenario -Id $id).checks | Where-Object { $_.id -in @('T.install', 'L.install') }).Count | Should -Be 1
        }
        foreach ($id in 'L.autoplay', 'L.done', 'L.fail', 'L.desync') {
            @((Get-Scenario -Id 'M_lobby').checks | Where-Object { $_.id -eq $id }).Count | Should -Be 1
        }
    }

    It 'Get-AutoSlotEnv returns the env of a slot and replaces {SAVE}' {
        $lobby = Get-Scenario -Id 'M_lobby'
        $host1 = Get-AutoSlotEnv -Scenario $lobby -SlotNumber 1 -Save 'MF3_TEST_B'
        $join2 = Get-AutoSlotEnv -Scenario $lobby -SlotNumber 2 -Save 'MF3_TEST_B'
        $host1['MF3_AUTO_MENU_LOBBY'] | Should -Be 'host'
        $join2['MF3_AUTO_MENU_LOBBY'] | Should -Be 'join'
        $host1['MF3_AUTO_MENU_SAVE'] | Should -Be 'MF3_TEST_B'
        $join2['MF3_AUTO_MENU_ADDR'] | Should -Be '127.0.0.1'
        (Get-AutoSlotEnv -Scenario (Get-Scenario -Id 'smoke') -SlotNumber 1).Count | Should -Be 0
    }

    It 'rejects a slot env with a bad name or a newline in a value' {
        $bad = '{"id":"X","slots":[{"env":{"PATH":"x"},"steps":[{"op":"mark"}]}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $bad -Source 't' } | Should -Throw '*MF3_ i wielkie*'
        $nl = ('{"id":"X","slots":[{"env":{"MF3_X":"a\nb"},"steps":[{"op":"mark"}]}]}') | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $nl -Source 't' } | Should -Throw '*nowej linii*'
        $ok = '{"id":"X","slots":[{"env":{"MF3_X":"a"},"steps":[{"op":"mark"}]}],"checks":[{"id":"a","type":"log","pattern":"p"}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $ok -Source 't' } | Should -Not -Throw
    }

    It 'gives the save name to the steps that need one' {
        $scenario = Get-Scenario -Id 'M_saves'
        $table = New-AutoSlotScenario -Scenario $scenario -SlotNumber 1 -RunId 'T' -Save 'MF3_TEST_B' -TimeoutScale 1.0
        $named = @($table['steps'] | Where-Object { $_['op'] -in @('probe_saves', 'load_wait_start') })
        $named.Count | Should -Be 1
        foreach ($step in $named) { $step['name'] | Should -Be 'MF3_TEST_B' }
    }

    It 'M_saves installs the mods of the save and enables the Lua bridge' {
        $scenario = Get-Scenario -Id 'M_saves'
        foreach ($mod in 'mod/mf3_bridge', 'mod/mf3_resync') {
            @(Get-AutoModSpec -Scenario $scenario | Where-Object { $_.Path -eq $mod }).Count | Should -Be 1
        }
        @($scenario.slots[0].config) | Should -Contain 'lua_bridge=1'
        @($scenario.slots[0].config) | Should -Contain 'menu_tile=1'
        @(Get-AutoModSpec -Scenario $scenario | Where-Object { $_.Path -eq 'mod/mf3_menu' }).Count | Should -Be 1
        $scenario.slots[0].env.MF3_AUTO_MENU_PROBES | Should -Be 'm8'
    }

    It 'M_lobby and M_tile ship the mods of the tile and the menu config' {
        foreach ($id in 'M_tile', 'M_lobby', 'M_ui_probe') {
            $scenario = Get-Scenario -Id $id
            @(Get-AutoModSpec -Scenario $scenario | Where-Object { $_.Path -eq 'mod/mf3_menu' }).Count | Should -Be 1
            foreach ($slot in @($scenario.slots)) { @($slot.config) | Should -Contain 'menu_tile=1' }
        }
        @(Get-AutoModSpec -Scenario (Get-Scenario -Id 'M_ui_probe') | Where-Object { $_.Path -eq 'mod/mf3_ui_probe' }).Count | Should -Be 1
    }
}

Describe 'M_modsync scenarios (Mod Hub download in the lobby, D-152)' {
    It 'ships the two scenarios in group MS, apart from group M' {
        $ms = @(Get-AutoScenarioList | Where-Object { $_.group -eq 'MS' } | ForEach-Object { $_.id } | Sort-Object)
        ($ms -join ',') | Should -Be 'M_modsync,M_modsync_hide'
        foreach ($id in 'M_modsync', 'M_modsync_hide') { @((Get-Scenario -Id $id).slots).Count | Should -Be 2 }
    }

    It 'gives the join the consent flag, the drop and the stop at ready, and the host only the stop' {
        foreach ($id in 'M_modsync', 'M_modsync_hide') {
            $scenario = Get-Scenario -Id $id
            $host1 = Get-AutoSlotEnv -Scenario $scenario -SlotNumber 1 -Save 'MF3_TEST_B'
            $join2 = Get-AutoSlotEnv -Scenario $scenario -SlotNumber 2 -Save 'MF3_TEST_B'
            $host1['MF3_AUTO_MENU_LOBBY'] | Should -Be 'host'
            $host1['MF3_AUTO_MENU_END'] | Should -Be 'ready'
            $host1['MF3_AUTO_MENU_SAVE'] | Should -Be 'MF3_TEST_B'
            $host1.ContainsKey('MF3_AUTO_MENU_DOWNLOAD') | Should -BeFalse
            $join2['MF3_AUTO_MENU_LOBBY'] | Should -Be 'join'
            $join2['MF3_AUTO_MENU_END'] | Should -Be 'ready'
            $join2['MF3_AUTO_MENU_DOWNLOAD'] | Should -Be '1'
            $join2['MF3_AUTO_MENU_DROP'] | Should -Be 'smallest'
        }
        (Get-AutoSlotEnv -Scenario (Get-Scenario -Id 'M_modsync') -SlotNumber 2 -Save 'x')['MF3_AUTO_MENU_DROP_MODE'] | Should -Be 'unsubscribe'
        (Get-AutoSlotEnv -Scenario (Get-Scenario -Id 'M_modsync_hide') -SlotNumber 2 -Save 'x')['MF3_AUTO_MENU_DROP_MODE'] | Should -Be 'hide'
    }

    It 'checks the download path and keeps the unsubscribe checks out of the hide variant' {
        $real = @((Get-Scenario -Id 'M_modsync').checks | ForEach-Object { $_.id })
        $hide = @((Get-Scenario -Id 'M_modsync_hide').checks | ForEach-Object { $_.id })
        foreach ($id in 'L.host_check', 'D.drop', 'D.missing', 'D.started', 'D.subscribe', 'D.installed', 'D.visible', 'D.done', 'D.join_ready', 'D.host_ready', 'L.fail') {
            $real | Should -Contain $id
            $hide | Should -Contain $id
        }
        $real | Should -Contain 'D.unsub'
        $real | Should -Contain 'D.removed'
        $hide | Should -Not -Contain 'D.unsub'
        $hide | Should -Contain 'D.hidden'
    }

    It 'ships the mods of the tile and the bridge, and the menu config, in both slots' {
        foreach ($id in 'M_modsync', 'M_modsync_hide') {
            $scenario = Get-Scenario -Id $id
            foreach ($mod in 'mod/mf3_menu', 'mod/mf3_bridge', 'mod/mf3_resync') {
                @(Get-AutoModSpec -Scenario $scenario | Where-Object { $_.Path -eq $mod }).Count | Should -Be 1
            }
            foreach ($slot in @($scenario.slots)) {
                @($slot.config) | Should -Contain 'menu_tile=1'
                @($slot.config) | Should -Contain 'lua_bridge=1'
            }
        }
    }
}

Describe 'M_lobby_kick and M_lobby_save scenarios (removal and save change in the lobby, D-130, D-131)' {
    It 'ships the two scenarios in group ML, apart from group M' {
        $ml = @(Get-AutoScenarioList | Where-Object { $_.group -eq 'ML' } | ForEach-Object { $_.id } | Sort-Object)
        ($ml -join ',') | Should -Be 'M_lobby_kick,M_lobby_save'
        foreach ($id in 'M_lobby_kick', 'M_lobby_save') { @((Get-Scenario -Id $id).slots).Count | Should -Be 2 }
    }

    It 'tells the host whom to remove and lets the join come back' {
        $scenario = Get-Scenario -Id 'M_lobby_kick'
        $host1 = Get-AutoSlotEnv -Scenario $scenario -SlotNumber 1 -Save 'MF3_TEST_B'
        $join2 = Get-AutoSlotEnv -Scenario $scenario -SlotNumber 2 -Save 'MF3_TEST_B'
        $host1['MF3_AUTO_MENU_LOBBY'] | Should -Be 'host'
        $host1['MF3_AUTO_MENU_KICK'] | Should -Be 'Join'
        $join2['MF3_AUTO_MENU_LOBBY'] | Should -Be 'join'
        $join2['MF3_AUTO_MENU_REJOIN'] | Should -Be '1'
        $host1.ContainsKey('MF3_AUTO_MENU_SAVE2') | Should -BeFalse
        @(Get-AutoMissingSaveOption -Scenario $scenario).Count | Should -Be 0
    }

    It 'gives the host the second save and skips the scenario without -Save2' {
        $scenario = Get-Scenario -Id 'M_lobby_save'
        $host1 = Get-AutoSlotEnv -Scenario $scenario -SlotNumber 1 -Save 'MF3_TEST_B' -Save2 'MF3_TEST_B2'
        $host1['MF3_AUTO_MENU_SAVE'] | Should -Be 'MF3_TEST_B'
        $host1['MF3_AUTO_MENU_SAVE2'] | Should -Be 'MF3_TEST_B2'
        (@(Get-AutoMissingSaveOption -Scenario $scenario) -join ',') | Should -Be '-Save2'
        @(Get-AutoMissingSaveOption -Scenario $scenario -Save2 'MF3_TEST_B2').Count | Should -Be 0
    }

    It 'checks the removal, the return and the change of the save' {
        $kick = @((Get-Scenario -Id 'M_lobby_kick').checks | ForEach-Object { $_.id })
        $save = @((Get-Scenario -Id 'M_lobby_save').checks | ForEach-Object { $_.id })
        foreach ($id in 'K.kick', 'K.gone', 'K.reason', 'K.rejoin', 'K.ready_twice', 'L.done', 'L.fail', 'L.desync') { $kick | Should -Contain $id }
        foreach ($id in 'S.save2_check', 'S.change', 'S.rev', 'S.ready_twice', 'L.done', 'L.fail', 'L.desync') { $save | Should -Contain $id }
    }
}

Describe 'Invoke-AutoScenario: the env of a slot reaches the game process (D-144)' {
    BeforeEach {
        $script:Fx = New-AutoFixture
        $script:Template = [System.IO.File]::ReadAllText($script:TemplatePath, [System.Text.Encoding]::UTF8)
        Mock Start-AutoInstance {
            $dir = Join-Path $script:AutoFx.User 'crash_dump'
            New-Item -ItemType Directory -Force -Path $dir | Out-Null
            [System.IO.File]::WriteAllText((Join-Path $dir 'stdout.txt'), "MF3AUTO run=r slot=1 t=0.0 ev=START steps=1 title=x`r`n")
            return [pscustomobject]@{ Id = 4242; HasExited = $true; ExitCode = 0 }
        }
        Mock Wait-AutoRun { return @{ Reason = 'exited'; ElapsedSec = 3; ExitCodes = @{ '1' = 0 }; Dumps = @() } }
        $script:FakeRepo = Join-Path $script:Fx.Root 'repo'
        foreach ($name in @('mf3_bridge', 'mf3_resync')) {
            New-Item -ItemType Directory -Force -Path (Join-Path $script:FakeRepo "mod/$name/content") | Out-Null
            Set-Content -LiteralPath (Join-Path $script:FakeRepo "mod/$name/mod.json") -Value '{}' -NoNewline
        }
        New-Item -ItemType Directory -Force -Path (Join-Path $script:FakeRepo 'mod/mf3_codec') | Out-Null
        Set-Content -LiteralPath (Join-Path $script:FakeRepo 'mod/mf3_codec/wire.lua') -Value 'wire' -NoNewline
        Mock Get-AutoRoot { return $script:FakeRepo }
    }

    It 'passes the slot env with {SAVE} replaced to Start-AutoInstance' {
        $scenario = Get-Scenario -Id 'smoke' | ConvertTo-Json -Depth 20 | ConvertFrom-Json
        $scenario.slots[0] | Add-Member -NotePropertyName env -NotePropertyValue ([pscustomobject]@{ MF3_AUTO_MENU_SAVE = '{SAVE}'; MF3_AUTO_MENU_LOBBY = 'host' })
        $ctx = Resolve-Option -Raw @{ Command = 'run'; GameDir = $script:Fx.Game; UserDataDir = $script:Fx.User }
        $opt = New-AutoOpt -Fx $script:Fx -Extra @{ Save = 'MF3_TEST_B' }
        $null = Invoke-AutoScenario -Scenario $scenario -Ctx $ctx -Opt $opt -RunDir (Join-Path $script:Fx.Root 'out/env1') -Template $script:Template
        Should -Invoke Start-AutoInstance -Times 1 -ParameterFilter {
            $ExtraEnv -and $ExtraEnv['MF3_AUTO_MENU_SAVE'] -eq 'MF3_TEST_B' -and $ExtraEnv['MF3_AUTO_MENU_LOBBY'] -eq 'host'
        }
    }
}

Describe 'Injected window clicks (D-150)' {
    BeforeAll {
        function New-ClickPlanFixture {
            param([hashtable]$Extra = @{})
            $entry = [pscustomobject]@{ after = 'start requested'; until = 'session start seen'; delay_s = 20; every_s = 10; max = 3; x = 0.9; y = 0.9 }
            foreach ($key in $Extra.Keys) { $entry | Add-Member -NotePropertyName $key -NotePropertyValue $Extra[$key] -Force }
            return New-AutoClickPlan -Entry $entry -Slot 1 -ProcessId 4242
        }
        $script:T0 = [datetime]'2026-12-12T10:00:00'
    }

    It 'builds a plan from the scenario entry with defaults' {
        $plan = New-AutoClickPlan -Entry ([pscustomobject]@{}) -Slot 2 -ProcessId 7
        $plan.Slot | Should -Be 2
        $plan.ProcessId | Should -Be 7
        $plan.After | Should -Be '.'
        $plan.Max | Should -Be 8
        $plan.Done | Should -BeFalse
    }

    It 'does not click before the trigger line has been logged' {
        $plan = New-ClickPlanFixture
        Test-AutoClickDue -Plan $plan -Line @('MF3BRIDGE something') -Now $script:T0.AddSeconds(100) | Should -BeFalse
        $plan.TriggerAt | Should -BeNullOrEmpty
    }

    It 'waits for the delay after the trigger and then clicks' {
        $plan = New-ClickPlanFixture
        $lines = @('x pid=4242 start requested: role=host')
        Test-AutoClickDue -Plan $plan -Line $lines -Now $script:T0 | Should -BeFalse
        $plan.TriggerAt | Should -Be $script:T0
        Test-AutoClickDue -Plan $plan -Line $lines -Now $script:T0.AddSeconds(19) | Should -BeFalse
        Test-AutoClickDue -Plan $plan -Line $lines -Now $script:T0.AddSeconds(20) | Should -BeTrue
    }

    It 'repeats at the interval and stops after max clicks' {
        $plan = New-ClickPlanFixture
        $lines = @('start requested')
        [void](Test-AutoClickDue -Plan $plan -Line $lines -Now $script:T0)
        $now = $script:T0.AddSeconds(20)
        Test-AutoClickDue -Plan $plan -Line $lines -Now $now | Should -BeTrue
        Register-AutoClick -Plan $plan -Now $now
        Test-AutoClickDue -Plan $plan -Line $lines -Now $now.AddSeconds(9) | Should -BeFalse
        Test-AutoClickDue -Plan $plan -Line $lines -Now $now.AddSeconds(10) | Should -BeTrue
        Register-AutoClick -Plan $plan -Now $now.AddSeconds(10)
        Register-AutoClick -Plan $plan -Now $now.AddSeconds(20)
        $plan.Count | Should -Be 3
        Test-AutoClickDue -Plan $plan -Line $lines -Now $now.AddSeconds(30) | Should -BeFalse
        $plan.Done | Should -BeTrue
    }

    It 'stops for good once the until line appears' {
        $plan = New-ClickPlanFixture
        $lines = @('start requested', 'start clicked: session start seen, releasing the world')
        Test-AutoClickDue -Plan $plan -Line $lines -Now $script:T0.AddSeconds(500) | Should -BeFalse
        $plan.Done | Should -BeTrue
        Test-AutoClickDue -Plan $plan -Line @('start requested') -Now $script:T0.AddSeconds(600) | Should -BeFalse
    }

    It 'clicks the instance of the plan from the lines of its own pid only' {
        $fx = New-AutoFixture
        $ctx = Resolve-Option -Raw @{ Command = 'run'; GameDir = $fx.Game; UserDataDir = $fx.User }
        New-Item -ItemType Directory -Force -Path $ctx.Layout.Mf3Dir | Out-Null
        $log = Join-Path $ctx.Layout.Mf3Dir 'bridge.log'
        [System.IO.File]::WriteAllText($log, "a pid=1 start requested: role=host`nb pid=2 other`n")
        $plan = @(
            (New-AutoClickPlan -Entry ([pscustomobject]@{ after = 'start requested'; delay_s = 0 }) -Slot 1 -ProcessId 1),
            (New-AutoClickPlan -Entry ([pscustomobject]@{ after = 'start requested'; delay_s = 0 }) -Slot 2 -ProcessId 2)
        )
        $inst = @(
            [pscustomobject]@{ Slot = 1; Process = [pscustomobject]@{ HasExited = $false; Id = 1 } },
            [pscustomobject]@{ Slot = 2; Process = [pscustomobject]@{ HasExited = $false; Id = 2 } }
        )
        $script:Clicked = @()
        Mock Invoke-AutoWindowClick { $script:Clicked += $Process.Id; return 'ok' }
        Invoke-AutoClickPlan -Plan $plan -Instances $inst -Ctx $ctx -Now $script:T0
        @($script:Clicked) | Should -Be @(1)
        $plan[0].Count | Should -Be 1
        $plan[1].Count | Should -Be 0
    }

    It 'ships no clicks in M_lobby and M_saves: the page pump starts the world (D-151)' {
        foreach ($slot in @((Get-Scenario -Id 'M_lobby').slots)) { $slot.PSObject.Properties['clicks'] | Should -BeNullOrEmpty }
        (Get-Scenario -Id 'M_saves').slots[0].PSObject.Properties['clicks'] | Should -BeNullOrEmpty
    }

    It 'checks that the pump, not a click, released the world' {
        foreach ($id in 'L.pump_release', 'L.no_click') {
            @((Get-Scenario -Id 'M_lobby').checks | Where-Object { $_.id -eq $id }).Count | Should -Be 1
        }
        @((Get-Scenario -Id 'M_saves').checks | Where-Object { $_.id -eq 'M8.no_click' }).Count | Should -Be 1
    }

    It 'rejects a bad regex, a bad fraction and a bad max in clicks' {
        $make = {
            param($Click)
            [pscustomobject]@{ id = 'X_c'; slots = @([pscustomobject]@{ steps = @([pscustomobject]@{ op = 'quit' }); clicks = @($Click) }) }
        }
        foreach ($bad in @{ after = '(' }, @{ x = 1.5 }, @{ y = 0 }, @{ max = 0 }) {
            $sc = & $make ([pscustomobject]$bad)
            { Assert-AutoScenario -Scenario $sc -Source 't' } | Should -Throw
        }
        $good = & $make ([pscustomobject]@{ after = 'a'; until = 'b'; x = 0.5; y = 0.5; max = 2 })
        { Assert-AutoScenario -Scenario $good -Source 't' } | Should -Not -Throw
    }
}

Describe 'Measurement of the v1 criterion (D-159)' {
    BeforeEach {
        $script:Fx = New-AutoFixture
        $script:Ctx = Resolve-Option -Raw @{ Command = 'run'; GameDir = $script:Fx.Game; UserDataDir = $script:Fx.User }
        $script:Park = Join-Path $script:Ctx.Layout.DevDir 'native_off'
    }

    It 'takes the save of a base scenario from -BaseSave and falls back to -Save' {
        $base = [pscustomobject]@{ id = 'X'; save = 'base' }
        $main = [pscustomobject]@{ id = 'Y' }
        $picked = Get-AutoScenarioSave -Scenario $base -Opt @{ Save = 'Big'; BaseSave = 'Big_base' }
        $picked.Name | Should -Be 'Big_base'
        $picked.Base | Should -BeTrue
        $fallback = Get-AutoScenarioSave -Scenario $base -Opt @{ Save = 'Big' }
        $fallback.Name | Should -Be 'Big'
        $fallback.Base | Should -BeFalse
        (Get-AutoScenarioSave -Scenario $main -Opt @{ Save = 'Big'; BaseSave = 'Big_base' }).Name | Should -Be 'Big'
    }

    It 'parks the installed native files, puts the backed-up original in place and brings everything back' {
        $bridge = Join-Path $script:Fx.Game 'mf3_bridge.dll'
        $proxy = Join-Path $script:Fx.Game 'version.dll'
        Set-Content -LiteralPath $bridge -Value 'bridge-build' -NoNewline
        Set-Content -LiteralPath $proxy -Value 'proxy-build' -NoNewline
        $backup = Join-Path $script:Ctx.Layout.BackupDir 'files/version.dll'
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $backup) | Out-Null
        Set-Content -LiteralPath $backup -Value 'proxy-original' -NoNewline
        $state = New-State
        $state.files = @(
            @{ name = 'version.dll'; existed = $true; originalSha256 = (Get-Sha256 -Path $backup); installedSha256 = (Get-Sha256 -Path $proxy) },
            @{ name = 'mf3_bridge.dll'; existed = $false; originalSha256 = ''; installedSha256 = (Get-Sha256 -Path $bridge) }
        )
        Save-State -Ctx $script:Ctx -State $state

        $suspended = Suspend-AutoNativeFile -Ctx $script:Ctx -ParkDir $script:Park
        @($suspended.Unmanaged).Count | Should -Be 0
        @($suspended.Parked).Count | Should -Be 2
        $bridge | Should -Not -Exist
        Get-Content -LiteralPath $proxy -Raw | Should -Be 'proxy-original'

        Resume-AutoNativeFile -Ctx $script:Ctx -Parked $suspended.Parked | Should -Be 2
        Get-Content -LiteralPath $bridge -Raw | Should -Be 'bridge-build'
        Get-Content -LiteralPath $proxy -Raw | Should -Be 'proxy-build'
        @(Get-ChildItem -LiteralPath $script:Park -File -ErrorAction SilentlyContinue).Count | Should -Be 0
    }

    It 'touches nothing when a native file is not the one mf3_dev installed' {
        $bridge = Join-Path $script:Fx.Game 'mf3_bridge.dll'
        Set-Content -LiteralPath $bridge -Value 'copied-by-hand' -NoNewline
        $suspended = Suspend-AutoNativeFile -Ctx $script:Ctx -ParkDir $script:Park
        @($suspended.Unmanaged) | Should -Contain 'mf3_bridge.dll'
        @($suspended.Parked).Count | Should -Be 0
        Get-Content -LiteralPath $bridge -Raw | Should -Be 'copied-by-hand'
    }

    It 'skips a native-off scenario on unmanaged native files and keeps them' {
        Set-Content -LiteralPath (Join-Path $script:Fx.Game 'mf3_bridge.dll') -Value 'copied-by-hand' -NoNewline
        Mock Start-AutoInstance { throw 'the game must not start' }
        $template = [System.IO.File]::ReadAllText($script:TemplatePath, [System.Text.Encoding]::UTF8)
        $opt = New-AutoOpt -Fx $script:Fx -Extra @{ BaseSave = 'Base' }
        $outcome = Invoke-AutoScenario -Scenario (Get-Scenario -Id 'V1_bare') -Ctx $script:Ctx -Opt $opt `
            -RunDir (Join-Path $script:Fx.Root 'out/run1') -Template $template
        $outcome.Verdict | Should -Be 'SKIP'
        $outcome.Metrics | Should -Be 'baseline'
        Should -Invoke Start-AutoInstance -Times 0
    }

    It 'makes no report without measured runs' {
        $plain = [pscustomobject]@{ Id = 'smoke'; Verdict = 'PASS'; Result = @(); Dir = $script:Fx.Root }
        Invoke-AutoV1Report -Outcome @($plain) -RunDir $script:Fx.Root | Should -Be ''
    }

    It 'ships group V1: a baseline without MF3 and a session with command timing' {
        $all = @(Get-AutoScenarioList)
        $v1 = @(Select-AutoScenario -All $all -Name @('V1') | ForEach-Object { $_.id })
        ($v1 -join ',') | Should -Be 'V1_bare,V1_session'
        $bare = Get-Scenario -Id 'V1_bare'
        $bare.native | Should -Be 'off'
        $bare.save | Should -Be 'base'
        $bare.metrics | Should -Be 'baseline'
        $session = Get-Scenario -Id 'V1_session'
        $session.metrics | Should -Be 'session'
        foreach ($slot in @($session.slots)) { @($slot.config) | Should -Contain 'cmd_timing=1' }
        foreach ($scenario in $bare, $session) {
            foreach ($slot in @($scenario.slots)) {
                $labels = @($slot.steps | Where-Object { $_.op -eq 'mark' } | ForEach-Object { $_.label })
                $labels | Should -Contain 'P1_1x'
                $labels | Should -Contain 'P2_4x'
            }
        }
        # the join sends no speed before its own actions: it marks the 4x phase on the speed the host set
        $join = @($session.slots)[1]
        $speeds = @($join.steps | Where-Object { $_.op -eq 'wait_speed' })
        $speeds.Count | Should -Be 2
        $speeds[0].speed | Should -Be 4
        $speeds[1].not | Should -BeTrue
        # both instances plan the road sites in the loaded world, before any phase and any build
        foreach ($slot in @($session.slots)) {
            $order = @($slot.steps | ForEach-Object { if ($_.op -eq 'mark') { $_.label } elseif ($_.op -eq 'job') { $_.job } else { '' } })
            $p1 = [array]::IndexOf($order, 'P1_1x')
            $planR1 = [array]::IndexOf($order, 'site name=R1 kind=road len=70')
            $planRJ = [array]::IndexOf($order, 'site name=RJ kind=road len=70 rot=5')
            $planR1 | Should -BeGreaterThan -1
            $planRJ | Should -BeGreaterThan -1
            $planR1 | Should -BeLessThan $p1
            $planRJ | Should -BeLessThan $p1
        }
        $stopped = @($session.checks | Where-Object { $_.id -eq 'V1.stopped' })[0]
        $stopped.pattern | Should -Not -Match 'connection lost'
        # the host quits last: its hold after the last build outlasts the join's wait, so the join never logs 'host connection lost'
        $slots = @($session.slots)
        foreach ($slot in $slots) { @($slot.steps)[-1].op | Should -Be 'quit' }
        $hostWaits = @(@($slots[0].steps) | Where-Object { $_.op -eq 'wait_sec' })
        $joinWaits = @(@($slots[1].steps) | Where-Object { $_.op -eq 'wait_sec' })
        [int]$hostWaits[-1].sec | Should -BeGreaterThan ([int]$joinWaits[-1].sec)
        @($session.checks | Where-Object { $_.id -eq 'V1.host_alive' }).Count | Should -Be 1
    }

    It 'rejects unknown measurement settings' {
        $bad = '{"id":"X","native":"maybe","slots":[{"steps":[{"op":"mark"}]}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $bad -Source 't' } | Should -Throw '*native*'
        $badMetrics = '{"id":"X","metrics":"fps","slots":[{"steps":[{"op":"mark"}]}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $badMetrics -Source 't' } | Should -Throw '*metrics*'
    }
}

Describe 'Quick profile, the time estimate and wait_ipc (D-171)' {
    BeforeAll {
        $script:QuickJson = @'
{
  "id": "QX", "title": "t", "estLoadSec": 10,
  "quick": { "suite": true, "timeoutSec": 600, "stallSec": 100 },
  "timeoutSec": 3000, "stallSec": 900,
  "slots": [
    { "steps": [
        { "op": "wait_event", "name": "mainMenuReady", "timeout": 240 },
        { "op": "load_save", "timeout": 300 },
        { "op": "wait_sec", "sec": 100, "quick": { "sec": 7 } },
        { "op": "wait_sec", "sec": 480, "quick": { "op": "wait_ipc", "body": "resync.status", "field": "completed", "ge": 1, "timeout": 480, "est": 40 } },
        { "op": "wait_sec", "sec": 50, "quick": { "skip": true } },
        { "op": "set_speed", "cycle": [2, 4, 1], "times": 31, "interval_sec": 0.1 },
        { "op": "quit" } ] }
  ],
  "checks": [
    { "id": "C.keep", "type": "log", "pattern": "a" },
    { "id": "C.warn", "type": "log", "pattern": "b", "quick": { "level": "warn", "min": 3 } },
    { "id": "C.drop", "type": "log", "pattern": "c", "quick": { "skip": true } }
  ]
}
'@
    }

    It 'applies the overrides, drops the skipped step and check, and leaves the original untouched' {
        $original = $script:QuickJson | ConvertFrom-Json
        $quick = Get-AutoQuickScenario -Scenario $original
        $steps = @($quick.slots[0].steps)
        $steps.Count | Should -Be 6
        $steps[2].sec | Should -Be 7
        $steps[2].op | Should -Be 'wait_sec'
        $steps[3].op | Should -Be 'wait_ipc'
        $steps[3].field | Should -Be 'completed'
        @($steps | Where-Object { $_.PSObject.Properties['quick'] }).Count | Should -Be 0
        @($quick.checks | ForEach-Object { $_.id }) | Should -Be @('C.keep', 'C.warn')
        $warn = @($quick.checks | Where-Object { $_.id -eq 'C.warn' })[0]
        $warn.level | Should -Be 'warn'
        $warn.min | Should -Be 3
        $quick.timeoutSec | Should -Be 600
        $quick.stallSec | Should -Be 100
        $quick.title | Should -Be '[quick] t'
        @($original.slots[0].steps).Count | Should -Be 7
        $original.slots[0].steps[2].sec | Should -Be 100
        $original.timeoutSec | Should -Be 3000
    }

    It 'returns a scenario without a quick block as it is' {
        $plain = '{"id":"P","title":"p","slots":[{"steps":[{"op":"wait_sec","sec":5}]}]}' | ConvertFrom-Json
        Test-AutoQuickProfile -Scenario $plain | Should -BeFalse
        (Get-AutoQuickScenario -Scenario $plain).title | Should -Be 'p'
    }

    It 'estimates the longest slot from the waits, the loads and the step estimates' {
        $original = $script:QuickJson | ConvertFrom-Json
        # menu 45 + load 10 + 100 + 480 + 50 + 30 x 0.1 + 30 allowance
        Get-AutoEstimateSec -Scenario $original | Should -Be 718
        $quick = Get-AutoQuickScenario -Scenario $original
        # menu 45 + load 10 + 7 + est 40 + 30 x 0.1 + 30 allowance
        Get-AutoEstimateSec -Scenario $quick | Should -Be 135
    }

    It 'validates the quick objects' {
        $noBlock = '{"id":"Z","slots":[{"steps":[{"op":"wait_sec","sec":5,"quick":{"sec":1}}]}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $noBlock -Source 't' } | Should -Throw '*quick*'
        $badOp = '{"id":"Z","quick":{},"slots":[{"steps":[{"op":"wait_sec","sec":5,"quick":{"op":"nope"}}]}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $badOp -Source 't' } | Should -Throw '*nope*'
        $badTimeout = '{"id":"Z","quick":{"timeoutSec":0},"slots":[{"steps":[{"op":"mark"}]}]}' | ConvertFrom-Json
        { Assert-AutoScenario -Scenario $badTimeout -Source 't' } | Should -Throw '*timeoutSec*'
        Assert-AutoScenario -Scenario ($script:QuickJson | ConvertFrom-Json) -Source 't'
        (Get-AutoOpName) | Should -Contain 'wait_ipc'
    }

    It 'selects the quick suite and turns it into the quick profile' {
        $all = @(Get-AutoScenarioList)
        $ids = @(Select-AutoScenario -All $all -Name @('quick') | ForEach-Object { $_.id })
        $ids | Should -Contain 'Q_session'
        $ids | Should -Contain 'M_lobby'
        $ids | Should -Not -Contain 'B_session'
    }

    It 'ships Q_session in one run instead of five, with adaptive waits and every phase' {
        $q = Get-Scenario -Id 'Q_session'
        $q.group | Should -Be 'Q'
        @($q.slots).Count | Should -Be 2
        foreach ($slot in @($q.slots)) {
            @($slot.steps | Where-Object { $_.op -eq 'wait_ipc' }).Count | Should -BeGreaterThan 2
            @($slot.steps)[-1].op | Should -Be 'quit'
            @($slot.config) | Should -Contain 'resync_debug=1'
        }
        $hostOps = @(@($q.slots)[0].steps | ForEach-Object { $_.op + ':' + (Get-AutoProp -Object $_ -Name 'body' -Default '') })
        $hostOps | Should -Contain 'ipc:resync.trigger:auto'
        $hostOps | Should -Contain 'ipc:resync.force_desync'
        $hostOps | Should -Contain 'reload_save:'
        @(@($q.slots)[1].steps | Where-Object { $_.op -eq 'reload_save' }).Count | Should -Be 1
        # the join leaves its world first, the host after it (B6)
        $joinLabels = @(@($q.slots)[1].steps | Where-Object { $_.op -eq 'mark' } | ForEach-Object { $_.label })
        $joinLabels[-1] | Should -Be 'E_join_world_change'
        # fewer minutes than the five scenarios it replaces
        $old = 0
        foreach ($id in 'B_session', 'B_resync', 'B_desync', 'B_exit', 'B_hash_ok') { $old += Get-AutoEstimateSec -Scenario (Get-Scenario -Id $id) }
        (Get-AutoEstimateSec -Scenario $q) | Should -BeLessThan ($old / 3)
        $waits = @($q.checks | Where-Object { $_.id -eq 'Q.waits' })
        $waits.Count | Should -Be 1
    }

    It 'gives every large-save and v1 scenario a quick profile with a shorter estimate' {
        foreach ($id in 'V1_bare', 'V1_session', 'V_large_baseline', 'V_large_session', 'V_large_drift') {
            $scenario = Get-Scenario -Id $id
            Test-AutoQuickProfile -Scenario $scenario | Should -BeTrue
            $quick = Get-AutoQuickScenario -Scenario $scenario
            (Get-AutoEstimateSec -Scenario $quick) | Should -BeLessThan ((Get-AutoEstimateSec -Scenario $scenario) / 2)
        }
        # the join waits for its own resync instead of a fixed time, and the host holds longer than the join in V1
        $large = Get-AutoQuickScenario -Scenario (Get-Scenario -Id 'V_large_session')
        @(@($large.slots)[1].steps | Where-Object { $_.op -eq 'wait_ipc' }).Count | Should -Be 1
        @(@($large.slots)[0].steps | Where-Object { $_.op -eq 'wait_ipc' }).Count | Should -Be 1
        $v1 = Get-AutoQuickScenario -Scenario (Get-Scenario -Id 'V1_session')
        $hostWaits = @(@($v1.slots)[0].steps | Where-Object { $_.op -eq 'wait_sec' })
        $joinWaits = @(@($v1.slots)[1].steps | Where-Object { $_.op -eq 'wait_sec' })
        [int]$hostWaits[-1].sec | Should -BeGreaterThan ([int]$joinWaits[-1].sec)
    }

    It 'refuses a plan that exceeds -BudgetMin before anything starts' {
        $fx = New-AutoFixture
        Mock Start-AutoInstance { throw 'must not start' }
        $opt = New-AutoOpt -Fx $fx -Extra @{ DryRun = $true; Scenario = @('B_session', 'B_resync'); BudgetMin = 5 }
        { Invoke-AutoRunCommand -Opt $opt } | Should -Throw '*BudgetMin*'
        Should -Invoke Start-AutoInstance -Times 0 -Exactly
    }

    It 'plans the quick suite within a small budget' {
        $fx = New-AutoFixture
        Mock Start-AutoInstance { throw 'must not start' }
        $opt = New-AutoOpt -Fx $fx -Extra @{ DryRun = $true; Scenario = @('quick'); BudgetMin = 20 }
        $code = @(Invoke-Mf3Auto -Opt $opt)[-1]
        $code | Should -Be 0
        Should -Invoke Write-Host -ParameterFilter { "$Object" -like '*plan: Q_session*' }
    }
}
