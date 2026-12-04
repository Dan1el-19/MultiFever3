#Requires -Modules @{ ModuleName = 'Pester'; ModuleVersion = '5.0.0' }
# Testy tools/mf3_auto.ps1 (Pester 5): generowanie sterownika, ocena logow, scenariusze i przebieg
# jednego scenariusza z podstawionym startem gry. Nic nie dotyka prawdziwej gry.

BeforeAll {
    . (Join-Path $PSScriptRoot '../../tools/mf3_auto.ps1')

    Mock Write-Host {}
    Mock Get-GameProcess { return @() }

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

    It 'selects by id, group and all' {
        $all = @(Get-AutoScenarioList)
        @(Select-AutoScenario -All $all -Name @('A1')).Count | Should -Be 1
        @(Select-AutoScenario -All $all -Name @('A')).Count | Should -Be 3
        @(Select-AutoScenario -All $all -Name @('B')).Count | Should -Be 4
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
