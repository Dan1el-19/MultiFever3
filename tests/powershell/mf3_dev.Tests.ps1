#Requires -Modules @{ ModuleName = 'Pester'; ModuleVersion = '5.0.0' }
# Testy tools/mf3_dev.ps1 (Pester 5) na falszywym folderze gry i falszywym %APPDATA%.
# Nic nie dotyka prawdziwej gry: kazdy test dostaje wlasny katalog w $TestDrive.

BeforeAll {
    . (Join-Path $PSScriptRoot '../../tools/mf3_dev.ps1')

    Mock Write-Host {}
    Mock Get-GameProcess { return @() }

    function New-Fixture {
        $root = Join-Path $TestDrive ([guid]::NewGuid().ToString('N'))
        $fx = @{
            Root = $root
            Game = Join-Path $root 'game'
            User = Join-Path $root 'appdata/Transport Fever 3'
            Src = Join-Path $root 'artifact'
        }
        New-Item -ItemType Directory -Force -Path $fx.Game, $fx.User, (Join-Path $fx.Src 'proxy'),
            (Join-Path $fx.Src 'game_bridge') | Out-Null
        Set-Content -LiteralPath (Join-Path $fx.Game 'TransportFever3.exe') -Value 'exe' -NoNewline
        Set-Content -LiteralPath (Join-Path $fx.Src 'proxy/version.dll') -Value 'proxy-v1' -NoNewline
        Set-Content -LiteralPath (Join-Path $fx.Src 'game_bridge/mf3_bridge.dll') -Value 'bridge-v1' -NoNewline
        $script:CurrentFx = $fx
        return $fx
    }

    function New-ModFolder {
        param([string]$Root, [string]$Name, [string]$Marker)
        $dir = Join-Path $Root $Name
        New-Item -ItemType Directory -Force -Path (Join-Path $dir 'content') | Out-Null
        Set-Content -LiteralPath (Join-Path $dir 'mod.json') -Value '{}' -NoNewline
        Set-Content -LiteralPath (Join-Path $dir 'content/mod.script.lua') -Value $Marker -NoNewline
        return $dir
    }

    function Invoke-Dev {
        param($Fx, [hashtable]$Extra)
        $options = @{ GameDir = $Fx.Game; UserDataDir = $Fx.User }
        foreach ($key in $Extra.Keys) { $options[$key] = $Extra[$key] }
        Invoke-Mf3Dev -Options $options
    }

    function Get-Text {
        param([string]$Path)
        return [System.IO.File]::ReadAllText($Path)
    }
}

Describe 'install / restore (DLL)' {
    It 'installs both DLLs from an artifact-like folder and verifies them' {
        $fx = New-Fixture
        Invoke-Dev $fx @{ Command = 'install'; From = $fx.Src }
        Get-Text (Join-Path $fx.Game 'version.dll') | Should -Be 'proxy-v1'
        Get-Text (Join-Path $fx.Game 'mf3_bridge.dll') | Should -Be 'bridge-v1'
        Join-Path $fx.User 'mf3/dev/state.json' | Should -Exist
    }

    It 'restore removes files that did not exist before and drops the state' {
        $fx = New-Fixture
        Invoke-Dev $fx @{ Command = 'install'; From = $fx.Src }
        Invoke-Dev $fx @{ Command = 'restore' }
        Join-Path $fx.Game 'version.dll' | Should -Not -Exist
        Join-Path $fx.Game 'mf3_bridge.dll' | Should -Not -Exist
        Join-Path $fx.User 'mf3/dev/state.json' | Should -Not -Exist
        Join-Path $fx.User 'mf3/dev/backup' | Should -Not -Exist
    }

    It 'backs up an existing DLL and restore brings back identical bytes' {
        $fx = New-Fixture
        Set-Content -LiteralPath (Join-Path $fx.Game 'version.dll') -Value 'other-proxy' -NoNewline
        Invoke-Dev $fx @{ Command = 'install'; From = $fx.Src }
        Get-Text (Join-Path $fx.Game 'version.dll') | Should -Be 'proxy-v1'
        Invoke-Dev $fx @{ Command = 'restore' }
        Get-Text (Join-Path $fx.Game 'version.dll') | Should -Be 'other-proxy'
        Join-Path $fx.Game 'mf3_bridge.dll' | Should -Not -Exist
    }

    It 'is idempotent: a second install keeps the very first original' {
        $fx = New-Fixture
        Set-Content -LiteralPath (Join-Path $fx.Game 'version.dll') -Value 'other-proxy' -NoNewline
        Invoke-Dev $fx @{ Command = 'install'; From = $fx.Src }
        Invoke-Dev $fx @{ Command = 'install'; From = $fx.Src }
        Set-Content -LiteralPath (Join-Path $fx.Src 'proxy/version.dll') -Value 'proxy-v2' -NoNewline
        Invoke-Dev $fx @{ Command = 'install'; From = $fx.Src }
        Get-Text (Join-Path $fx.Game 'version.dll') | Should -Be 'proxy-v2'
        Invoke-Dev $fx @{ Command = 'restore' }
        Get-Text (Join-Path $fx.Game 'version.dll') | Should -Be 'other-proxy'
    }

    It 'restore is a no-op without a state' {
        $fx = New-Fixture
        { Invoke-Dev $fx @{ Command = 'restore' } } | Should -Not -Throw
    }

    It 'dry-run changes nothing' {
        $fx = New-Fixture
        Set-Content -LiteralPath (Join-Path $fx.Game 'version.dll') -Value 'other-proxy' -NoNewline
        Invoke-Dev $fx @{ Command = 'install'; From = $fx.Src; DryRun = $true }
        Get-Text (Join-Path $fx.Game 'version.dll') | Should -Be 'other-proxy'
        Join-Path $fx.Game 'mf3_bridge.dll' | Should -Not -Exist
        Join-Path $fx.User 'mf3' | Should -Not -Exist
    }

    It 'refuses a folder without TransportFever3.exe' {
        $fx = New-Fixture
        { Invoke-Mf3Dev -Options @{ Command = 'install'; GameDir = $fx.Root; UserDataDir = $fx.User; From = $fx.Src } } |
            Should -Throw '*TransportFever3.exe*'
        Join-Path $fx.Root 'version.dll' | Should -Not -Exist
    }

    It 'refuses to install or restore while the game runs' {
        $fx = New-Fixture
        Mock Get-GameProcess { return [pscustomobject]@{ Id = 4242 } }
        { Invoke-Dev $fx @{ Command = 'install'; From = $fx.Src } } | Should -Throw '*4242*'
        Join-Path $fx.Game 'version.dll' | Should -Not -Exist
    }

    It 'restore refuses a DLL changed after install unless -Force' {
        $fx = New-Fixture
        Invoke-Dev $fx @{ Command = 'install'; From = $fx.Src }
        Set-Content -LiteralPath (Join-Path $fx.Game 'version.dll') -Value 'tampered' -NoNewline
        { Invoke-Dev $fx @{ Command = 'restore' } } | Should -Throw '*Force*'
        Get-Text (Join-Path $fx.Game 'version.dll') | Should -Be 'tampered'
        Invoke-Dev $fx @{ Command = 'restore'; Force = $true }
        Join-Path $fx.Game 'version.dll' | Should -Not -Exist
    }

    It 'installs from a zip' {
        $fx = New-Fixture
        $zip = Join-Path $fx.Root 'artifact.zip'
        Compress-Archive -Path (Join-Path $fx.Src '*') -DestinationPath $zip
        Invoke-Dev $fx @{ Command = 'install'; From = $zip }
        Get-Text (Join-Path $fx.Game 'mf3_bridge.dll') | Should -Be 'bridge-v1'
    }

    It 'needs a source' {
        $fx = New-Fixture
        { Invoke-Dev $fx @{ Command = 'install' } } | Should -Throw
    }

    It 'rejects two sources at once' {
        $fx = New-Fixture
        { Invoke-Dev $fx @{ Command = 'install'; From = $fx.Src; Pr = 5 } } | Should -Throw
    }

    It 'status runs after install' {
        $fx = New-Fixture
        Invoke-Dev $fx @{ Command = 'install'; From = $fx.Src }
        { Invoke-Dev $fx @{ Command = 'status' } } | Should -Not -Throw
    }
}

Describe 'install from GitHub (mocked gh)' {
    BeforeEach {
        Mock Invoke-Gh {
            $joined = $Arguments -join ' '
            if ($joined -eq 'api repos/o/r/pulls/14') { return '{"head":{"sha":"abcdef1234567890"}}' }
            if ($joined -like 'api repos/o/r/actions/runs?head_sha=abcdef1234567890*') {
                return '{"workflow_runs":[{"id":2,"created_at":"2026-12-01T10:00:00Z","status":"completed","conclusion":"failure"},{"id":1,"created_at":"2026-12-01T09:00:00Z","status":"completed","conclusion":"success"}]}'
            }
            if ($joined -eq 'api repos/o/r/actions/runs/2/artifacts') { return '{"artifacts":[]}' }
            if ($joined -eq 'api repos/o/r/actions/runs/1/artifacts') {
                return '{"artifacts":[{"name":"mf3-windows-x64","expired":false}]}'
            }
            if ($joined -eq 'api repos/o/r/actions/runs/7') {
                return '{"head_sha":"1234567abcdef","conclusion":"success"}'
            }
            if ($joined -eq 'api repos/o/r/actions/runs/7/artifacts') {
                return '{"artifacts":[{"name":"mf3-windows-x64","expired":false}]}'
            }
            if ($joined -like 'run download*') {
                $dir = $Arguments[[array]::IndexOf($Arguments, '-D') + 1]
                Copy-Item -Path (Join-Path $script:CurrentFx.Src '*') -Destination $dir -Recurse
                return ''
            }
            throw "unexpected gh call: $joined"
        }
    }

    It 'picks the newest run of the PR head that has the artifact' {
        $fx = New-Fixture
        Invoke-Dev $fx @{ Command = 'install'; Pr = 14; Repo = 'o/r' }
        Get-Text (Join-Path $fx.Game 'version.dll') | Should -Be 'proxy-v1'
        $state = Get-Content -LiteralPath (Join-Path $fx.User 'mf3/dev/state.json') -Raw | ConvertFrom-Json
        $state.source | Should -BeLike 'PR #14, run 1 *'
    }

    It 'installs a given run' {
        $fx = New-Fixture
        Invoke-Dev $fx @{ Command = 'install'; Run = 7; Repo = 'o/r' }
        Get-Text (Join-Path $fx.Game 'mf3_bridge.dll') | Should -Be 'bridge-v1'
    }
}

Describe 'Invoke-Gh' {
    AfterEach {
        Remove-Item -Path 'Function:\gh' -ErrorAction SilentlyContinue
    }

    It 'keeps stderr (hints) out of the returned JSON' {
        function global:gh { $global:LASTEXITCODE = 0; Write-Output '{"a":1}'; Write-Error 'hint: cos' }
        $text = Invoke-Gh -Arguments @('api', 'x')
        (ConvertFrom-Json -InputObject $text).a | Should -Be 1
    }

    It 'puts stdout and stderr into the error on a non-zero exit' {
        function global:gh { $global:LASTEXITCODE = 3; Write-Output 'out-text'; Write-Error 'boom-text' }
        { Invoke-Gh -Arguments @('api', 'x') } | Should -Throw '*boom-text*'
    }
}

Describe 'mods' {
    It 'installs a mod into mods/ and restore removes it' {
        $fx = New-Fixture
        $mod = New-ModFolder -Root $fx.Root -Name 'mf3_spike' -Marker 'v1'
        Invoke-Dev $fx @{ Command = 'install'; Mod = @($mod) }
        Get-Text (Join-Path $fx.User 'mods/mf3_spike/content/mod.script.lua') | Should -Be 'v1'
        Invoke-Dev $fx @{ Command = 'restore' }
        Join-Path $fx.User 'mods/mf3_spike' | Should -Not -Exist
    }

    It 'backs up a mod of the same name and restores it' {
        $fx = New-Fixture
        $existing = New-ModFolder -Root (Join-Path $fx.User 'mods') -Name 'mf3_spike' -Marker 'original'
        $mod = New-ModFolder -Root $fx.Root -Name 'mf3_spike' -Marker 'new'
        Invoke-Dev $fx @{ Command = 'install'; Mod = @($mod) }
        Get-Text (Join-Path $existing 'content/mod.script.lua') | Should -Be 'new'
        Invoke-Dev $fx @{ Command = 'restore' }
        Get-Text (Join-Path $existing 'content/mod.script.lua') | Should -Be 'original'
    }

    It 'refuses a folder without mod.json' {
        $fx = New-Fixture
        $dir = Join-Path $fx.Root 'not_a_mod'
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        { Invoke-Dev $fx @{ Command = 'install'; Mod = @($dir) } } | Should -Throw '*mod.json*'
    }

    It 'copies folders listed in mf3_include.json into the mod and keeps the manifest out of the game' {
        $fx = New-Fixture
        $repo = Join-Path $fx.Root 'repo/mod'
        $mod = New-ModFolder -Root $repo -Name 'mf3_bridge' -Marker 'bridge'
        $codec = Join-Path $repo 'mf3_codec'
        New-Item -ItemType Directory -Force -Path $codec | Out-Null
        Set-Content -LiteralPath (Join-Path $codec 'wire.lua') -Value 'wire' -NoNewline
        Set-Content -LiteralPath (Join-Path $mod 'mf3_include.json') -Value '{ "include": [ { "from": "../mf3_codec", "to": "content/mf3_codec" } ] }' -NoNewline
        Invoke-Dev $fx @{ Command = 'install'; Mod = @($mod) }
        Get-Text (Join-Path $fx.User 'mods/mf3_bridge/content/mf3_codec/wire.lua') | Should -Be 'wire'
        Get-Text (Join-Path $fx.User 'mods/mf3_bridge/content/mod.script.lua') | Should -Be 'bridge'
        Join-Path $fx.User 'mods/mf3_bridge/mf3_include.json' | Should -Not -Exist
        Join-Path $mod 'content/mf3_codec' | Should -Not -Exist
        Invoke-Dev $fx @{ Command = 'install'; Mod = @($mod) }
        Join-Path $fx.User 'mods/mf3_bridge/content/mf3_codec/mf3_codec' | Should -Not -Exist
        Invoke-Dev $fx @{ Command = 'restore' }
        Join-Path $fx.User 'mods/mf3_bridge' | Should -Not -Exist
    }

    It 'overwrites an already present include target instead of nesting it' {
        $fx = New-Fixture
        $repo = Join-Path $fx.Root 'repo/mod'
        $mod = New-ModFolder -Root $repo -Name 'mf3_bridge' -Marker 'bridge'
        $codec = Join-Path $repo 'mf3_codec'
        New-Item -ItemType Directory -Force -Path $codec, (Join-Path $mod 'content/mf3_codec') | Out-Null
        Set-Content -LiteralPath (Join-Path $codec 'wire.lua') -Value 'new' -NoNewline
        Set-Content -LiteralPath (Join-Path $mod 'content/mf3_codec/wire.lua') -Value 'stale' -NoNewline
        Set-Content -LiteralPath (Join-Path $mod 'mf3_include.json') -Value '{ "include": [ { "from": "../mf3_codec", "to": "content/mf3_codec" } ] }' -NoNewline
        Invoke-Dev $fx @{ Command = 'install'; Mod = @($mod) }
        Get-Text (Join-Path $fx.User 'mods/mf3_bridge/content/mf3_codec/wire.lua') | Should -Be 'new'
        Join-Path $fx.User 'mods/mf3_bridge/content/mf3_codec/mf3_codec' | Should -Not -Exist
    }

    It 'fails with a clear message when the included folder is missing' {
        $fx = New-Fixture
        $mod = New-ModFolder -Root (Join-Path $fx.Root 'repo/mod') -Name 'mf3_bridge' -Marker 'bridge'
        Set-Content -LiteralPath (Join-Path $mod 'mf3_include.json') -Value '{ "include": [ { "from": "../mf3_codec", "to": "content/mf3_codec" } ] }' -NoNewline
        { Invoke-Dev $fx @{ Command = 'install'; Mod = @($mod) } } | Should -Throw '*mf3_codec*'
        Join-Path $fx.User 'mods/mf3_bridge' | Should -Not -Exist
    }

    It 'rejects an include target outside the mod' {
        $fx = New-Fixture
        $repo = Join-Path $fx.Root 'repo/mod'
        $mod = New-ModFolder -Root $repo -Name 'mf3_bridge' -Marker 'bridge'
        New-Item -ItemType Directory -Force -Path (Join-Path $repo 'mf3_codec') | Out-Null
        Set-Content -LiteralPath (Join-Path $mod 'mf3_include.json') -Value '{ "include": [ { "from": "../mf3_codec", "to": "../evil" } ] }' -NoNewline
        { Invoke-Dev $fx @{ Command = 'install'; Mod = @($mod) } } | Should -Throw '*..*'
    }

    It 'the repo mf3_bridge manifest points at an existing mod/mf3_codec' {
        $repoMod = Join-Path $PSScriptRoot '../../mod'
        $manifest = Get-Content -LiteralPath (Join-Path $repoMod 'mf3_bridge/mf3_include.json') -Raw | ConvertFrom-Json
        @($manifest.include).Count | Should -BeGreaterThan 0
        foreach ($item in @($manifest.include)) {
            Join-Path (Join-Path $repoMod 'mf3_bridge') $item.from | Should -Exist
        }
        Join-Path $repoMod 'mf3_codec/codec.lua' | Should -Exist
    }

    It 'installs DLLs and mods together' {
        $fx = New-Fixture
        $mod = New-ModFolder -Root $fx.Root -Name 'mf3_ui_probe' -Marker 'x'
        Invoke-Dev $fx @{ Command = 'install'; From = $fx.Src; Mod = @($mod) }
        Join-Path $fx.User 'mods/mf3_ui_probe/mod.json' | Should -Exist
        Join-Path $fx.Game 'version.dll' | Should -Exist
    }
}

Describe 'config' {
    It 'ConvertTo-ConfigText: last duplicate wins, header comment, CRLF' {
        $text = ConvertTo-ConfigText -Entry @('sync=host', 'sync_port=1', 'sync_port=2')
        $text | Should -Match 'sync=host'
        $text | Should -Match 'sync_port=2'
        $text | Should -Not -Match 'sync_port=1'
        $text | Should -Match "`r`n"
    }

    It 'ConvertTo-ConfigText rejects malformed entries' {
        { ConvertTo-ConfigText -Entry @('noequals') } | Should -Throw
        { ConvertTo-ConfigText -Entry @('bad key=1') } | Should -Throw
        { ConvertTo-ConfigText -Entry @('key=') } | Should -Throw
    }

    It 'writes mf3/config.txt from a preset without BOM, restore removes it' {
        $fx = New-Fixture
        Invoke-Dev $fx @{ Command = 'config'; Preset = 'log' }
        $path = Join-Path $fx.User 'mf3/config.txt'
        Get-Text $path | Should -Match 'log_commands=1'
        Get-Text $path | Should -Match 'log_scripts=1'
        [System.IO.File]::ReadAllBytes($path)[0] | Should -Be ([byte][char]'#')
        Invoke-Dev $fx @{ Command = 'restore' }
        $path | Should -Not -Exist
    }

    It 'keeps and restores the original config.txt' {
        $fx = New-Fixture
        $path = Join-Path $fx.User 'mf3/config.txt'
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $path) | Out-Null
        Set-Content -LiteralPath $path -Value 'reseed=1' -NoNewline
        Invoke-Dev $fx @{ Command = 'config'; Preset = 'loopback'; Set = @('sync_port=27151') }
        Get-Text $path | Should -Match 'sync=loopback'
        Get-Text $path | Should -Match 'sync_port=27151'
        Invoke-Dev $fx @{ Command = 'config'; Preset = 'off' }
        Invoke-Dev $fx @{ Command = 'restore' }
        Get-Text $path | Should -Be 'reseed=1'
    }

    It 'writes an arbitrary file with -File and does not track it' {
        $fx = New-Fixture
        $path = Join-Path $fx.Root 'host.txt'
        Invoke-Dev $fx @{ Command = 'config'; Preset = 'host'; File = $path }
        Get-Text $path | Should -Match 'sync=host'
        Join-Path $fx.User 'mf3/dev/state.json' | Should -Not -Exist
        Join-Path $fx.User 'mf3/config.txt' | Should -Not -Exist
    }

    It 'needs -Preset or -Set and knows its presets' {
        $fx = New-Fixture
        { Invoke-Dev $fx @{ Command = 'config' } } | Should -Throw
        { Invoke-Dev $fx @{ Command = 'config'; Preset = 'nope' } } | Should -Throw
    }
}

Describe 'clean-logs and collect' {
    It 'clean-logs removes bridge logs and stdout.txt but not config.txt' {
        $fx = New-Fixture
        $mf3 = Join-Path $fx.User 'mf3'
        $crash = Join-Path $fx.User 'crash_dump'
        New-Item -ItemType Directory -Force -Path $mf3, $crash | Out-Null
        Set-Content -LiteralPath (Join-Path $mf3 'bridge.log') -Value 'a'
        Set-Content -LiteralPath (Join-Path $mf3 'commands.log') -Value 'b'
        Set-Content -LiteralPath (Join-Path $mf3 'commands.log.1') -Value 'c'
        Set-Content -LiteralPath (Join-Path $mf3 'config.txt') -Value 'reseed=1'
        Set-Content -LiteralPath (Join-Path $crash 'stdout.txt') -Value 'd'
        Invoke-Dev $fx @{ Command = 'clean-logs' }
        Join-Path $mf3 'bridge.log' | Should -Not -Exist
        Join-Path $mf3 'commands.log' | Should -Not -Exist
        Join-Path $mf3 'commands.log.1' | Should -Not -Exist
        Join-Path $crash 'stdout.txt' | Should -Not -Exist
        Join-Path $mf3 'config.txt' | Should -Exist
    }

    It 'clean-logs dry-run keeps everything' {
        $fx = New-Fixture
        $mf3 = Join-Path $fx.User 'mf3'
        New-Item -ItemType Directory -Force -Path $mf3 | Out-Null
        Set-Content -LiteralPath (Join-Path $mf3 'bridge.log') -Value 'a'
        Invoke-Dev $fx @{ Command = 'clean-logs'; DryRun = $true }
        Join-Path $mf3 'bridge.log' | Should -Exist
    }

    It 'Split-LogByPid groups lines and keeps continuation lines with the previous pid' {
        $groups = Split-LogByPid -Line @(
            '2026-12-01T10:00:00.000Z pid=111 a',
            '2026-12-01T10:00:01.000Z pid=222 b',
            'continuation',
            '2026-12-01T10:00:02.000Z pid=111 c')
        $groups['111'].Count | Should -Be 2
        $groups['222'].Count | Should -Be 2
    }

    It 'collect copies logs, config, stdout and splits logs per pid' {
        $fx = New-Fixture
        $mf3 = Join-Path $fx.User 'mf3'
        $crash = Join-Path $fx.User 'crash_dump'
        New-Item -ItemType Directory -Force -Path $mf3, $crash | Out-Null
        Set-Content -LiteralPath (Join-Path $mf3 'bridge.log') -Value @(
            '2026-12-01T10:00:00.000Z pid=111 mf3_bridge loaded',
            '2026-12-01T10:00:01.000Z pid=222 mf3_bridge loaded',
            '2026-12-01T10:00:02.000Z pid=111 sync ACTIVE')
        Set-Content -LiteralPath (Join-Path $mf3 'config.txt') -Value 'sync=host'
        Set-Content -LiteralPath (Join-Path $crash 'stdout.txt') -Value 'game output'
        $out = Join-Path $fx.Root 'out'
        Invoke-Dev $fx @{ Command = 'collect'; OutDir = $out; Label = 'test run' }

        $dest = @(Get-ChildItem -LiteralPath $out -Directory)
        $dest.Count | Should -Be 1
        $dest[0].Name | Should -Match '^\d{8}-\d{6}-test_run$'
        Join-Path $dest[0].FullName 'mf3/bridge.log' | Should -Exist
        Join-Path $dest[0].FullName 'mf3/config.txt' | Should -Exist
        Join-Path $dest[0].FullName 'stdout.txt' | Should -Exist
        Join-Path $dest[0].FullName 'manifest.txt' | Should -Exist
        $pid111 = @(Get-Content -LiteralPath (Join-Path $dest[0].FullName 'pid-111/bridge.log'))
        $pid111.Count | Should -Be 2
        $pid111 -join ' ' | Should -Not -Match 'pid=222'
        Join-Path $dest[0].FullName 'pid-222/bridge.log' | Should -Exist
        Get-Text (Join-Path $dest[0].FullName 'manifest.txt') | Should -Match 'TransportFever3.exe sha256: [0-9a-f]{64}'
    }

    It 'collect works without any logs' {
        $fx = New-Fixture
        { Invoke-Dev $fx @{ Command = 'collect'; OutDir = (Join-Path $fx.Root 'out') } } | Should -Not -Throw
    }
}

Describe 'start' {
    BeforeEach {
        Mock Start-GameProcess { return 1234 }
    }

    It 'starts one instance with the main config (no MF3_CONFIG)' {
        $fx = New-Fixture
        Invoke-Dev $fx @{ Command = 'start' }
        Should -Invoke Start-GameProcess -Times 1 -Exactly -ParameterFilter { $EnvVars.Count -eq 0 -and $ExePath -like '*TransportFever3.exe' }
    }

    It 'starts two instances: host and join configs, MF3_CONFIG only for the configured ones' {
        $fx = New-Fixture
        Invoke-Dev $fx @{ Command = 'start'; Instances = 2; DelaySeconds = 0 }
        Should -Invoke Start-GameProcess -Times 2 -Exactly
        Should -Invoke Start-GameProcess -Times 1 -Exactly -ParameterFilter { $EnvVars['MF3_CONFIG'] -like '*instance1.txt' }
        Should -Invoke Start-GameProcess -Times 1 -Exactly -ParameterFilter { $EnvVars['MF3_CONFIG'] -like '*instance2.txt' }
        Get-Text (Join-Path $fx.User 'mf3/dev/instance1.txt') | Should -Match 'sync=host'
        Get-Text (Join-Path $fx.User 'mf3/dev/instance2.txt') | Should -Match 'sync=join'
    }

    It 'adds sync_intercept=1 with -SyncIntercept' {
        $fx = New-Fixture
        Invoke-Dev $fx @{ Command = 'start'; Instances = 2; DelaySeconds = 0; SyncIntercept = $true }
        Get-Text (Join-Path $fx.User 'mf3/dev/instance1.txt') | Should -Match 'sync_intercept=1'
        Get-Text (Join-Path $fx.User 'mf3/dev/instance2.txt') | Should -Match 'sync_intercept=1'
    }

    It '-Slot 2 starts only the second instance' {
        $fx = New-Fixture
        Invoke-Dev $fx @{ Command = 'start'; Slot = 2 }
        Should -Invoke Start-GameProcess -Times 1 -Exactly -ParameterFilter { $EnvVars['MF3_CONFIG'] -like '*instance2.txt' }
    }

    It 'uses a given config file for a slot and rejects a missing one' {
        $fx = New-Fixture
        $cfg = Join-Path $fx.Root 'custom.txt'
        Set-Content -LiteralPath $cfg -Value 'sync=loopback'
        Invoke-Dev $fx @{ Command = 'start'; Config1 = $cfg }
        Should -Invoke Start-GameProcess -Times 1 -Exactly -ParameterFilter { $EnvVars['MF3_CONFIG'] -eq $cfg }
        { Invoke-Dev $fx @{ Command = 'start'; Config1 = (Join-Path $fx.Root 'missing.txt') } } | Should -Throw
    }

    It 'dry-run starts nothing' {
        $fx = New-Fixture
        Invoke-Dev $fx @{ Command = 'start'; Instances = 2; DryRun = $true }
        Should -Invoke Start-GameProcess -Times 0 -Exactly
        Join-Path $fx.User 'mf3/dev/instance1.txt' | Should -Not -Exist
    }

    It 'refuses a folder without the game exe' {
        $fx = New-Fixture
        { Invoke-Mf3Dev -Options @{ Command = 'start'; GameDir = $fx.Root; UserDataDir = $fx.User } } | Should -Throw
        Should -Invoke Start-GameProcess -Times 0 -Exactly
    }
}

Describe 'options' {
    It 'rejects an unknown command and unknown option' {
        $fx = New-Fixture
        { Invoke-Dev $fx @{ Command = 'frobnicate' } } | Should -Throw
        { Invoke-Dev $fx @{ Command = 'status'; Bogus = 1 } } | Should -Throw
    }

    It 'prints help without a command' {
        $fx = New-Fixture
        { Invoke-Dev $fx @{} } | Should -Not -Throw
    }
}
