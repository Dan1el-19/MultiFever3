<#
.SYNOPSIS
    Narzędzie deweloperskie MultiFever3: instalacja i zdejmowanie mf3_bridge.dll / version.dll, config,
    logi, mody testowe i start 1 lub 2 instancji gry (Windows PowerShell 5.1 albo PowerShell 7).

.DESCRIPTION
    Polecenia (pierwszy argument): install, config, clean-logs, collect, restore, start, status, help.
    Pełny opis, przykłady i zasady bezpieczeństwa: docs/MF3_DEV.md.

    Wspólne parametry:
      -GameDir      katalog gry z TransportFever3.exe (domyślnie C:\GOG Games\Transport Fever 3). Skrypt
                    odmawia pracy w katalogu bez TransportFever3.exe i nie dotyka niczego poza: -GameDir
                    (version.dll, mf3_bridge.dll), -UserDataDir (mf3\, mods\, crash_dump\stdout.txt)
                    oraz plikami wskazanymi jawnie.
      -UserDataDir  dane użytkownika gry (domyślnie %APPDATA%\Transport Fever 3).
      -DryRun       nic nie zmienia, tylko wypisuje, co zrobiłoby polecenie.
      -Force        pomija ochronę przed nadpisaniem plików zmienionych po instalacji (restore).

.EXAMPLE
    .\tools\mf3_dev.ps1 install -Pr 14 -Mod .\spike\mf3_spike
.EXAMPLE
    .\tools\mf3_dev.ps1 config -Preset loopback
.EXAMPLE
    .\tools\mf3_dev.ps1 start -Instances 2
#>
[CmdletBinding()]
param(
    [Parameter(Position = 0)]
    [ValidateSet('install', 'config', 'clean-logs', 'collect', 'restore', 'start', 'status', 'help')]
    [string]$Command,
    [string]$GameDir = 'C:\GOG Games\Transport Fever 3',
    [string]$UserDataDir,
    [string]$Repo = 'Dan1el-19/MultiFever3',
    [int]$Pr,
    [long]$Run,
    [string]$From,
    [string[]]$Mod,
    [string]$Preset,
    [string[]]$Set,
    [string]$File,
    [string]$OutDir,
    [string]$Label,
    [ValidateSet(1, 2)]
    [int]$Instances = 1,
    [ValidateSet(0, 1, 2)]
    [int]$Slot = 0,
    [string]$Config1,
    [string]$Config2,
    [string]$Preset1,
    [string]$Preset2,
    [switch]$SyncIntercept,
    [int]$DelaySeconds = 5,
    [switch]$DryRun,
    [switch]$Force
)

# ----------------------------------------------------------------------------------------------
# Wyjście
# ----------------------------------------------------------------------------------------------

function Write-Info {
    param([string]$Text)
    Write-Host $Text
}

function Write-Warn {
    param([string]$Text)
    Write-Host "UWAGA: $Text" -ForegroundColor Yellow
}

function Show-Usage {
    Write-Host @'
mf3_dev.ps1 <polecenie> [opcje]

  install     -Pr <nr> | -Run <id> | -From <folder|zip>  [-Mod <folder moda> ...]
              Kopia zapasowa oryginałów, wgranie version.dll i mf3_bridge.dll (+ mody do mods\),
              weryfikacja SHA-256. Ponowne wywołanie jest bezpieczne (kopia zapasowa zostaje
              pierwotna).
  config      -Preset off|log|reseed|loopback|host|join  i/lub  -Set klucz=wartość ...
              [-File <plik>]  (bez -File: mf3\config.txt, z kopią zapasową oryginału)
  clean-logs  Usuwa logi mostka (mf3\*.log*) i crash_dump\stdout.txt.
  collect     [-OutDir <folder>] [-Label <nazwa>]  Zbiera logi, config i skróty do folderu z datą,
              logi dodatkowo rozdzielone na pid-<PID>\.
  restore     [-Force]  Przywraca oryginały (DLL, mody, config) i weryfikuje SHA-256.
  start       [-Instances 1|2] [-Slot 1|2] [-Config1/-Config2 <plik>] [-Preset1/-Preset2 <nazwa>]
              [-SyncIntercept] [-DelaySeconds <s>]  Startuje grę (druga instancja dostaje własny
              config przez MF3_CONFIG).
  status      Pokazuje, co jest zainstalowane i czy zgadza się z zapisanym stanem.

Wspólne: -GameDir <katalog gry>  -UserDataDir <katalog danych>  -DryRun  -Force
Szczegóły: docs/MF3_DEV.md
'@
}

# ----------------------------------------------------------------------------------------------
# Opcje i układ katalogów
# ----------------------------------------------------------------------------------------------

function Resolve-FullPath {
    param([string]$Path)
    return $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
}

function Resolve-Option {
    param([hashtable]$Raw)
    $o = @{
        Command = ''
        GameDir = 'C:\GOG Games\Transport Fever 3'
        UserDataDir = ''
        Repo = 'Dan1el-19/MultiFever3'
        Pr = 0
        Run = 0
        From = ''
        Mod = @()
        Preset = ''
        Set = @()
        File = ''
        OutDir = ''
        Label = ''
        Instances = 1
        Slot = 0
        Config1 = ''
        Config2 = ''
        Preset1 = ''
        Preset2 = ''
        SyncIntercept = $false
        DelaySeconds = 5
        DryRun = $false
        Force = $false
    }
    foreach ($key in @($Raw.Keys)) {
        if (-not $o.ContainsKey($key)) { throw "Nieznana opcja: $key" }
        $o[$key] = $Raw[$key]
    }
    foreach ($key in @('Command', 'GameDir', 'UserDataDir', 'Repo', 'From', 'Preset', 'File', 'OutDir', 'Label',
            'Config1', 'Config2', 'Preset1', 'Preset2')) {
        if ($null -eq $o[$key]) { $o[$key] = '' }
    }
    $o.Mod = @($o.Mod | Where-Object { $_ })
    $o.Set = @($o.Set | Where-Object { $_ })
    $o.DryRun = [bool]$o.DryRun
    $o.Force = [bool]$o.Force
    $o.SyncIntercept = [bool]$o.SyncIntercept
    if ($o.Instances -notin 1, 2) { throw 'Opcja -Instances przyjmuje 1 albo 2.' }
    if ($o.Slot -notin 0, 1, 2) { throw 'Opcja -Slot przyjmuje 1 albo 2.' }

    $o.GameDir = (Resolve-FullPath -Path $o.GameDir).TrimEnd('\', '/')
    if (-not $o.UserDataDir) {
        $appData = $env:APPDATA
        if (-not $appData) { throw 'Brak %APPDATA%: podaj -UserDataDir.' }
        $o.UserDataDir = Join-Path $appData 'Transport Fever 3'
    }
    $o.UserDataDir = (Resolve-FullPath -Path $o.UserDataDir).TrimEnd('\', '/')

    $mf3 = Join-Path $o.UserDataDir 'mf3'
    $dev = Join-Path $mf3 'dev'
    $o.Layout = @{
        Mf3Dir = $mf3
        DevDir = $dev
        BackupDir = Join-Path $dev 'backup'
        StatePath = Join-Path $dev 'state.json'
        ConfigPath = Join-Path $mf3 'config.txt'
        ModsDir = Join-Path $o.UserDataDir 'mods'
        StdoutPath = Join-Path (Join-Path $o.UserDataDir 'crash_dump') 'stdout.txt'
        ExePath = Join-Path $o.GameDir 'TransportFever3.exe'
    }
    return $o
}

function Assert-GameDir {
    param($Ctx)
    if (-not (Test-Path -LiteralPath $Ctx.Layout.ExePath -PathType Leaf)) {
        throw "To nie jest katalog gry: brak TransportFever3.exe w '$($Ctx.GameDir)'. Podaj -GameDir."
    }
}

function Assert-UnderRoot {
    param([string]$Path, [string]$Root)
    $full = [System.IO.Path]::GetFullPath($Path)
    $rootFull = [System.IO.Path]::GetFullPath($Root).TrimEnd('\', '/')
    $prefix = $rootFull + [System.IO.Path]::DirectorySeparatorChar
    if (-not $full.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "Odmowa: ścieżka '$full' leży poza '$rootFull'."
    }
}

function Get-GameProcess {
    param([string]$GameDir)
    $found = @()
    foreach ($proc in @(Get-Process -Name 'TransportFever3' -ErrorAction SilentlyContinue)) {
        $path = $null
        try { $path = $proc.Path } catch { $path = $null }
        if (-not $path -or (Split-Path -Parent $path) -eq $GameDir) { $found += $proc }
    }
    return $found
}

function Assert-GameNotRunning {
    param($Ctx)
    $running = @(Get-GameProcess -GameDir $Ctx.GameDir)
    if ($running.Count -gt 0) {
        $ids = ($running | ForEach-Object { $_.Id }) -join ', '
        throw "Gra jest uruchomiona (PID $ids). Zamknij ją (bez zapisu) i spróbuj ponownie."
    }
}

# ----------------------------------------------------------------------------------------------
# Operacje na plikach (jedyne miejsca, które cokolwiek zmieniają; respektują -DryRun)
# ----------------------------------------------------------------------------------------------

function Get-Sha256 {
    param([string]$Path)
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Get-TreeSha256 {
    param([string]$Dir)
    $root = (Resolve-Path -LiteralPath $Dir).ProviderPath.TrimEnd('\', '/')
    $lines = New-Object System.Collections.Generic.List[string]
    foreach ($item in @(Get-ChildItem -LiteralPath $root -Recurse -File -Force)) {
        $relative = $item.FullName.Substring($root.Length + 1).Replace('\', '/')
        $lines.Add($relative + "`t" + (Get-Sha256 -Path $item.FullName))
    }
    $sorted = $lines.ToArray()
    [System.Array]::Sort($sorted, [System.StringComparer]::Ordinal)
    $bytes = [System.Text.Encoding]::UTF8.GetBytes(($sorted -join "`n"))
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        return [System.BitConverter]::ToString($sha.ComputeHash($bytes)).Replace('-', '').ToLowerInvariant()
    } finally {
        $sha.Dispose()
    }
}

function New-Mf3Directory {
    param($Ctx, [string]$Path)
    if ($Ctx.DryRun) { return }
    if (-not (Test-Path -LiteralPath $Path)) { New-Item -ItemType Directory -Path $Path -Force | Out-Null }
}

function Copy-Mf3File {
    param($Ctx, [string]$Source, [string]$Destination)
    if ($Ctx.DryRun) {
        Write-Info "[DRY-RUN] kopiuj $Source -> $Destination"
        return
    }
    New-Mf3Directory -Ctx $Ctx -Path (Split-Path -Parent $Destination)
    Copy-Item -LiteralPath $Source -Destination $Destination -Force
}

function Copy-Mf3Tree {
    param($Ctx, [string]$Source, [string]$Destination)
    if ($Ctx.DryRun) {
        Write-Info "[DRY-RUN] kopiuj folder $Source -> $Destination"
        return
    }
    New-Mf3Directory -Ctx $Ctx -Path (Split-Path -Parent $Destination)
    if (Test-Path -LiteralPath $Destination) { Remove-Item -LiteralPath $Destination -Recurse -Force }
    Copy-Item -LiteralPath $Source -Destination $Destination -Recurse
}

function Remove-Mf3Path {
    param($Ctx, [string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) { return }
    if ($Ctx.DryRun) {
        Write-Info "[DRY-RUN] usuń $Path"
        return
    }
    Remove-Item -LiteralPath $Path -Recurse -Force
}

function Write-Mf3Text {
    param($Ctx, [string]$Path, [string]$Text)
    if ($Ctx.DryRun) {
        Write-Info "[DRY-RUN] zapisz $Path"
        return
    }
    New-Mf3Directory -Ctx $Ctx -Path (Split-Path -Parent $Path)
    # UTF-8 bez BOM: mostek czyta config.txt bajt po bajcie i BOM zepsułby pierwszy klucz.
    [System.IO.File]::WriteAllText($Path, $Text, (New-Object System.Text.UTF8Encoding($false)))
}

# Kopiuje plik, który gra może mieć otwarty do zapisu (logi), bez blokowania.
function Copy-SharedFile {
    param($Ctx, [string]$Source, [string]$Destination)
    if ($Ctx.DryRun) {
        Write-Info "[DRY-RUN] zbierz $Source -> $Destination"
        return
    }
    New-Mf3Directory -Ctx $Ctx -Path (Split-Path -Parent $Destination)
    $in = New-Object System.IO.FileStream($Source, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read,
        [System.IO.FileShare]::ReadWrite)
    try {
        $out = [System.IO.File]::Create($Destination)
        try { $in.CopyTo($out) } finally { $out.Dispose() }
    } finally {
        $in.Dispose()
    }
}

function Read-LogLine {
    param([string]$Path)
    $lines = New-Object System.Collections.Generic.List[string]
    $stream = New-Object System.IO.FileStream($Path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read,
        [System.IO.FileShare]::ReadWrite)
    try {
        $reader = New-Object System.IO.StreamReader($stream, [System.Text.Encoding]::UTF8)
        try {
            while ($true) {
                $text = $reader.ReadLine()
                if ($null -eq $text) { break }
                $lines.Add($text)
            }
        } finally {
            $reader.Dispose()
        }
    } finally {
        $stream.Dispose()
    }
    return $lines.ToArray()
}

# Rozdziela linie logu po `pid=<N>` (linie bez pid należą do poprzedniego pid).
function Split-LogByPid {
    param([string[]]$Line)
    $groups = @{}
    $current = 'unknown'
    foreach ($text in @($Line)) {
        if ($text -match '\spid=(\d+)(\s|$)') { $current = $Matches[1] }
        if (-not $groups.ContainsKey($current)) {
            $groups[$current] = New-Object System.Collections.Generic.List[string]
        }
        $groups[$current].Add($text)
    }
    return $groups
}

# ----------------------------------------------------------------------------------------------
# Stan (mf3\dev\state.json): co zainstalowano i skąd przywrócić
# ----------------------------------------------------------------------------------------------

function ConvertTo-PlainObject {
    param($InputObject)
    if ($null -eq $InputObject) { return $null }
    if ($InputObject -is [System.Management.Automation.PSCustomObject]) {
        $table = @{}
        foreach ($prop in $InputObject.PSObject.Properties) {
            $table[$prop.Name] = ConvertTo-PlainObject -InputObject $prop.Value
        }
        return $table
    }
    if ($InputObject -is [System.Collections.IEnumerable] -and $InputObject -isnot [string]) {
        $list = @()
        foreach ($item in $InputObject) { $list += , (ConvertTo-PlainObject -InputObject $item) }
        return , $list
    }
    return $InputObject
}

function New-State {
    return @{
        version = 1
        gameDir = ''
        userDataDir = ''
        createdAt = ''
        source = ''
        files = @()
        mods = @()
        config = $null
    }
}

function Read-State {
    param($Ctx)
    $state = New-State
    $path = $Ctx.Layout.StatePath
    if (-not (Test-Path -LiteralPath $path)) { return $state }
    try {
        $plain = ConvertTo-PlainObject -InputObject (ConvertFrom-Json -InputObject (Get-Content -LiteralPath $path -Raw -Encoding UTF8))
    } catch {
        throw "Uszkodzony plik stanu '$path': $($_.Exception.Message). Usuń go ręcznie po sprawdzeniu kopii w '$($Ctx.Layout.BackupDir)'."
    }
    foreach ($key in @($plain.Keys)) { $state[$key] = $plain[$key] }
    $state.files = @($state.files | Where-Object { $null -ne $_ })
    $state.mods = @($state.mods | Where-Object { $null -ne $_ })
    return $state
}

function Save-State {
    param($Ctx, $State)
    if ($Ctx.DryRun) { return }
    if ($State.files.Count -eq 0 -and $State.mods.Count -eq 0 -and $null -eq $State.config) {
        Remove-Mf3Path -Ctx $Ctx -Path $Ctx.Layout.StatePath
        return
    }
    $json = ConvertTo-Json -InputObject $State -Depth 8
    Write-Mf3Text -Ctx $Ctx -Path $Ctx.Layout.StatePath -Text $json
}

function Find-Entry {
    param($List, [string]$Name)
    foreach ($entry in @($List)) {
        if ($entry.name -eq $Name) { return $entry }
    }
    return $null
}

function Initialize-State {
    param($Ctx, $State)
    if ($State.createdAt) { return }
    $State.createdAt = (Get-Date).ToString('s')
    $State.userDataDir = $Ctx.UserDataDir
}

# ----------------------------------------------------------------------------------------------
# GitHub (gh CLI): artefakt mf3-windows-x64 z CI
# ----------------------------------------------------------------------------------------------

function Invoke-Gh {
    param([string[]]$Arguments)
    if (-not (Get-Command -Name 'gh' -ErrorAction SilentlyContinue)) {
        throw 'Brak GitHub CLI (gh) w PATH. Zainstaluj gh i wykonaj "gh auth login", albo użyj -From <folder|zip>.'
    }
    # stdout i stderr osobno: gh potrafi pisać podpowiedzi ("hint:") na stderr, a wynik jest JSON-em
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $errorFile = [System.IO.Path]::GetTempFileName()
    try {
        $output = & gh @Arguments 2>$errorFile
        $code = $LASTEXITCODE
        $errorText = ''
        if (Test-Path -LiteralPath $errorFile) { $errorText = [System.IO.File]::ReadAllText($errorFile) }
    } finally {
        $ErrorActionPreference = $previous
        Remove-Item -LiteralPath $errorFile -Force -ErrorAction SilentlyContinue
    }
    $text = ($output | Out-String)
    if ($code -ne 0) { throw "gh $($Arguments -join ' ') zakończone kodem ${code}: $text$errorText" }
    return $text
}

function Save-CiArtifact {
    param($Ctx, [string]$Stage)
    $repo = $Ctx.Repo
    $artifactName = 'mf3-windows-x64'
    $runId = [long]0
    $description = ''
    if ($Ctx.Run -gt 0) {
        $runId = [long]$Ctx.Run
        $info = ConvertFrom-Json -InputObject (Invoke-Gh -Arguments @('api', "repos/$repo/actions/runs/$runId"))
        $description = "run $runId (commit $(([string]$info.head_sha).Substring(0, 7)), $($info.conclusion))"
        $artifacts = ConvertFrom-Json -InputObject (Invoke-Gh -Arguments @('api', "repos/$repo/actions/runs/$runId/artifacts"))
        $hit = @($artifacts.artifacts | Where-Object { $null -ne $_ -and $_.name -eq $artifactName -and -not $_.expired })
        if ($hit.Count -eq 0) { throw "Run $runId nie ma artefaktu '$artifactName' (brak albo wygasł)." }
    } else {
        $pull = ConvertFrom-Json -InputObject (Invoke-Gh -Arguments @('api', "repos/$repo/pulls/$($Ctx.Pr)"))
        $sha = [string]$pull.head.sha
        $runs = ConvertFrom-Json -InputObject (Invoke-Gh -Arguments @('api', "repos/$repo/actions/runs?head_sha=$sha&per_page=50"))
        foreach ($candidate in @($runs.workflow_runs | Sort-Object -Property created_at -Descending)) {
            if ($null -eq $candidate) { continue }
            $artifacts = ConvertFrom-Json -InputObject (Invoke-Gh -Arguments @('api', "repos/$repo/actions/runs/$($candidate.id)/artifacts"))
            $hit = @($artifacts.artifacts | Where-Object { $null -ne $_ -and $_.name -eq $artifactName -and -not $_.expired })
            if ($hit.Count -gt 0) {
                $runId = [long]$candidate.id
                $description = "PR #$($Ctx.Pr), run $runId (commit $($sha.Substring(0, 7)), $($candidate.status)/$($candidate.conclusion))"
                break
            }
        }
        if ($runId -eq 0) {
            throw "PR #$($Ctx.Pr) (commit $sha): brak runu CI z artefaktem '$artifactName' (CI jeszcze trwa, build się nie udał albo artefakt wygasł)."
        }
    }
    Write-Info "Pobieram artefakt '$artifactName' z $description"
    Invoke-Gh -Arguments @('run', 'download', "$runId", '-R', $repo, '-n', $artifactName, '-D', $Stage) | Out-Null
    return $description
}

# Zwraca @{ Dir; Description; Temp } ze źródłem DLL (folder, rozpakowany zip albo pobrany artefakt).
function Resolve-Source {
    param($Ctx)
    $sources = 0
    if ($Ctx.Pr -gt 0) { $sources++ }
    if ($Ctx.Run -gt 0) { $sources++ }
    if ($Ctx.From) { $sources++ }
    if ($sources -gt 1) { throw 'Podaj tylko jedno źródło: -Pr, -Run albo -From.' }
    if ($sources -eq 0) { return $null }

    if ($Ctx.From) {
        $path = Resolve-FullPath -Path $Ctx.From
        if (Test-Path -LiteralPath $path -PathType Container) {
            return @{ Dir = $path; Description = "folder $path"; Temp = $false }
        }
        if ((Test-Path -LiteralPath $path -PathType Leaf) -and $path -like '*.zip') {
            $stage = Join-Path ([System.IO.Path]::GetTempPath()) ('mf3_dev_' + [guid]::NewGuid().ToString('N'))
            Expand-Archive -LiteralPath $path -DestinationPath $stage -Force
            return @{ Dir = $stage; Description = "zip $path"; Temp = $true }
        }
        throw "-From: '$path' nie jest folderem ani plikiem .zip."
    }
    $stage = Join-Path ([System.IO.Path]::GetTempPath()) ('mf3_dev_' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $stage -Force | Out-Null
    $description = Save-CiArtifact -Ctx $Ctx -Stage $stage
    return @{ Dir = $stage; Description = $description; Temp = $true }
}

# Szuka pliku po nazwie w całym źródle (artefakt CI ma podfoldery proxy\ i game_bridge\).
function Find-BridgeFile {
    param([string]$Dir, [string]$Name)
    $hits = @(Get-ChildItem -LiteralPath $Dir -Recurse -File -Filter $Name)
    if ($hits.Count -eq 0) { return $null }
    if ($hits.Count -gt 1) {
        throw "Źródło ma $($hits.Count) plików '$Name': $(($hits | ForEach-Object { $_.FullName }) -join '; ')."
    }
    return $hits[0].FullName
}

# ----------------------------------------------------------------------------------------------
# install
# ----------------------------------------------------------------------------------------------

function Install-BridgeFile {
    param($Ctx, $State, [string]$Name, [string]$SourcePath)
    $target = Join-Path $Ctx.GameDir $Name
    $sourceSha = Get-Sha256 -Path $SourcePath
    $entry = Find-Entry -List $State.files -Name $Name
    if ($null -eq $entry) {
        $existed = Test-Path -LiteralPath $target
        $entry = @{ name = $Name; existed = [bool]$existed; originalSha256 = ''; installedSha256 = '' }
        if ($existed) {
            $entry.originalSha256 = Get-Sha256 -Path $target
            $backup = Join-Path (Join-Path $Ctx.Layout.BackupDir 'files') $Name
            Copy-Mf3File -Ctx $Ctx -Source $target -Destination $backup
            if (-not $Ctx.DryRun -and (Get-Sha256 -Path $backup) -ne $entry.originalSha256) {
                throw "Kopia zapasowa '$backup' ma inny SHA-256 niż oryginał. Przerywam."
            }
            Write-Info "  kopia zapasowa ${Name}: $backup (SHA-256 $($entry.originalSha256))"
        } else {
            Write-Info "  $Name nie istniał w katalogu gry (restore go usunie)"
        }
        $State.files = @($State.files) + @($entry)
    }
    $current = ''
    if (Test-Path -LiteralPath $target) { $current = Get-Sha256 -Path $target }
    if ($current -eq $sourceSha) {
        Write-Info "  ${Name}: już zainstalowany (SHA-256 $sourceSha), bez zmian"
        $entry.installedSha256 = $sourceSha
        return
    }
    if ($current -and $entry.installedSha256 -and $current -ne $entry.installedSha256) {
        Write-Warn "$Name w katalogu gry był zmieniony po poprzedniej instalacji, nadpisuję (oryginał nadal w kopii)."
    }
    Copy-Mf3File -Ctx $Ctx -Source $SourcePath -Destination $target
    if (-not $Ctx.DryRun -and (Get-Sha256 -Path $target) -ne $sourceSha) {
        throw "Weryfikacja SHA-256 nie powiodła się dla '$target'."
    }
    $entry.installedSha256 = $sourceSha
    Write-Info "  ${Name}: zainstalowany (SHA-256 $sourceSha)"
}

# Manifest dodatkowych folderów moda (mf3_include.json w korzeniu folderu moda):
#   { "include": [ { "from": "../mf3_codec", "to": "content/mf3_codec" } ] }
# "from" liczy się względem folderu moda, "to" względem korzenia moda w grze. Dzięki temu
# mod/mf3_bridge dostaje mod/mf3_codec przy każdej instalacji (ręcznej, -Pr i z mf3_auto).
# Instalowana jest kopia robocza: manifest nie trafia do gry, źródło w repo zostaje bez zmian.
function New-Mf3StagedMod {
    param([string]$SourceDir, [string]$ManifestPath)
    $name = Split-Path -Leaf $SourceDir
    try {
        $manifest = [System.IO.File]::ReadAllText($ManifestPath) | ConvertFrom-Json
    } catch {
        throw "Manifest '$ManifestPath' nie jest poprawnym JSON-em: $($_.Exception.Message)"
    }
    $items = @()
    if ($null -ne $manifest -and $manifest.PSObject.Properties.Name -contains 'include') { $items = @($manifest.include) }
    foreach ($item in $items) {
        $from = ''
        $to = ''
        if ($item.PSObject.Properties.Name -contains 'from') { $from = [string]$item.from }
        if ($item.PSObject.Properties.Name -contains 'to') { $to = [string]$item.to }
        if (-not $from -or -not $to) { throw "Manifest '$ManifestPath': każdy wpis include wymaga pól from i to." }
        if ([System.IO.Path]::IsPathRooted($to) -or (($to -replace '\\', '/') -split '/') -contains '..') {
            throw "Manifest '$ManifestPath': 'to' musi być ścieżką względną bez '..' ('$to')."
        }
        $fromPath = Resolve-FullPath -Path (Join-Path $SourceDir $from)
        if (-not (Test-Path -LiteralPath $fromPath -PathType Container)) {
            throw "Mod '$name' wymaga folderu '$from' ($fromPath), którego nie ma. Uruchom skrypt z pełnego drzewa repo (mod/mf3_codec obok moda)."
        }
    }
    $stageRoot = Join-Path ([System.IO.Path]::GetTempPath()) ('mf3_mod_' + [guid]::NewGuid().ToString('N'))
    $staged = Join-Path $stageRoot $name
    New-Item -ItemType Directory -Path $stageRoot -Force | Out-Null
    Copy-Item -LiteralPath $SourceDir -Destination $staged -Recurse
    Remove-Item -LiteralPath (Join-Path $staged 'mf3_include.json') -Force
    foreach ($item in $items) {
        $fromPath = Resolve-FullPath -Path (Join-Path $SourceDir ([string]$item.from))
        $destination = Join-Path $staged (([string]$item.to) -replace '/', [System.IO.Path]::DirectorySeparatorChar)
        if (Test-Path -LiteralPath $destination) { Remove-Item -LiteralPath $destination -Recurse -Force }
        New-Item -ItemType Directory -Path (Split-Path -Parent $destination) -Force | Out-Null
        Copy-Item -LiteralPath $fromPath -Destination $destination -Recurse
    }
    return @{ Dir = $staged; Root = $stageRoot }
}

function Install-ModFolder {
    param($Ctx, $State, [string]$SourceDir)
    $source = (Resolve-FullPath -Path $SourceDir).TrimEnd('\', '/')
    if (-not (Test-Path -LiteralPath (Join-Path $source 'mod.json') -PathType Leaf)) {
        throw "Folder moda '$source' nie ma mod.json w korzeniu."
    }
    $manifest = Join-Path $source 'mf3_include.json'
    if (Test-Path -LiteralPath $manifest -PathType Leaf) {
        $staged = New-Mf3StagedMod -SourceDir $source -ManifestPath $manifest
        try {
            Install-ModTree -Ctx $Ctx -State $State -Source $staged.Dir
        } finally {
            Remove-Item -LiteralPath $staged.Root -Recurse -Force -ErrorAction SilentlyContinue
        }
        return
    }
    Install-ModTree -Ctx $Ctx -State $State -Source $source
}

function Install-ModTree {
    param($Ctx, $State, [string]$Source)
    $name = Split-Path -Leaf $Source
    $target = Join-Path $Ctx.Layout.ModsDir $name
    Assert-UnderRoot -Path $target -Root $Ctx.Layout.ModsDir
    $sourceTree = Get-TreeSha256 -Dir $Source
    $entry = Find-Entry -List $State.mods -Name $name
    if ($null -eq $entry) {
        $existed = Test-Path -LiteralPath $target
        $entry = @{ name = $name; existed = [bool]$existed; originalTreeSha256 = ''; installedTreeSha256 = '' }
        if ($existed) {
            $entry.originalTreeSha256 = Get-TreeSha256 -Dir $target
            $backup = Join-Path (Join-Path $Ctx.Layout.BackupDir 'mods') $name
            Copy-Mf3Tree -Ctx $Ctx -Source $target -Destination $backup
            if (-not $Ctx.DryRun -and (Get-TreeSha256 -Dir $backup) -ne $entry.originalTreeSha256) {
                throw "Kopia zapasowa moda '$backup' różni się od oryginału. Przerywam."
            }
            Write-Info "  kopia zapasowa moda ${name}: $backup"
        }
        $State.mods = @($State.mods) + @($entry)
    }
    if ((Test-Path -LiteralPath $target) -and (Get-TreeSha256 -Dir $target) -eq $sourceTree) {
        Write-Info "  mod ${name}: już zainstalowany, bez zmian"
        $entry.installedTreeSha256 = $sourceTree
        return
    }
    Remove-Mf3Path -Ctx $Ctx -Path $target
    Copy-Mf3Tree -Ctx $Ctx -Source $source -Destination $target
    if (-not $Ctx.DryRun -and (Get-TreeSha256 -Dir $target) -ne $sourceTree) {
        throw "Weryfikacja moda '$name' nie powiodła się."
    }
    $entry.installedTreeSha256 = $sourceTree
    Write-Info "  mod ${name}: zainstalowany w $target"
}

function Assert-StateMatchesGame {
    param($Ctx, $State)
    if ($State.gameDir -and ($State.gameDir -ne $Ctx.GameDir) -and $State.files.Count -gt 0) {
        throw "Stan dotyczy innej instalacji gry ('$($State.gameDir)'). Najpierw restore z tym -GameDir albo usuń '$($Ctx.Layout.StatePath)'."
    }
}

function Invoke-InstallCommand {
    param($Ctx)
    Assert-GameDir -Ctx $Ctx
    Assert-GameNotRunning -Ctx $Ctx
    if ($Ctx.Pr -le 0 -and $Ctx.Run -le 0 -and -not $Ctx.From -and $Ctx.Mod.Count -eq 0) {
        throw 'install: podaj źródło DLL (-Pr <nr>, -Run <id> albo -From <folder|zip>) i/lub -Mod <folder moda>.'
    }
    $state = Read-State -Ctx $Ctx
    Assert-StateMatchesGame -Ctx $Ctx -State $state

    $source = Resolve-Source -Ctx $Ctx
    try {
        Write-Info "Gra: $($Ctx.GameDir)"
        if ($Ctx.DryRun) { Write-Info '[DRY-RUN] nic nie zostanie zmienione' }
        if ($null -ne $source) {
            $found = @{}
            foreach ($name in @('version.dll', 'mf3_bridge.dll')) {
                $path = Find-BridgeFile -Dir $source.Dir -Name $name
                if ($null -eq $path) {
                    Write-Warn "$name nie ma w źródle ($($source.Description)), pomijam."
                } else {
                    $found[$name] = $path
                }
            }
            if ($found.Count -eq 0) { throw "Źródło ($($source.Description)) nie zawiera version.dll ani mf3_bridge.dll." }
            Write-Info "Źródło: $($source.Description)"
            Initialize-State -Ctx $Ctx -State $state
            $state.gameDir = $Ctx.GameDir
            $state.source = $source.Description
            foreach ($name in @('version.dll', 'mf3_bridge.dll')) {
                if ($found.ContainsKey($name)) {
                    Install-BridgeFile -Ctx $Ctx -State $state -Name $name -SourcePath $found[$name]
                }
            }
        }
        if ($Ctx.Mod.Count -gt 0) {
            Initialize-State -Ctx $Ctx -State $state
            foreach ($modDir in $Ctx.Mod) { Install-ModFolder -Ctx $Ctx -State $state -SourceDir $modDir }
        }
        Save-State -Ctx $Ctx -State $state
    } finally {
        if ($null -ne $source -and $source.Temp -and (Test-Path -LiteralPath $source.Dir)) {
            Remove-Item -LiteralPath $source.Dir -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
    if (-not $Ctx.DryRun) { Write-Info 'Gotowe. Przywrócenie oryginałów: mf3_dev.ps1 restore' }
}

# ----------------------------------------------------------------------------------------------
# config
# ----------------------------------------------------------------------------------------------

function Get-KnownConfigKey {
    return @('log_commands', 'log_scripts', 'reseed', 'sync', 'sync_address', 'sync_port', 'sync_intercept',
        'sync_steps_per_tick', 'sync_input_delay', 'lua_bridge', 'resync_provider', 'resync_debug',
        'probe_alloc', 'probe_gametime', 'det_script_pool', 'det_sim_step', 'det_free_id_sort',
        'det_getlocaltime', 'sync_verify', 'sync_save', 'sync_mods', 'stage_match', 'stage_ttl_ms', 'build_wire', 'build_costs', 'build_native_forms',
        'autosave', 'autosave_interval_min', 'autosave_tag', 'world_sums', 'auto_jobs', 'unpause_to_start', 'menu_tile',
        'probe_menu')
}

function Get-PresetEntry {
    param([string]$Name)
    $presets = @{
        off = @()
        log = @('log_commands=1', 'log_scripts=1')
        reseed = @('log_commands=1', 'log_scripts=1', 'reseed=1')
        loopback = @('sync=loopback')
        host = @('sync=host')
        join = @('sync=join')
    }
    if (-not $presets.ContainsKey($Name)) {
        throw "Nieznany preset '$Name'. Dostępne: $((@($presets.Keys) | Sort-Object) -join ', ')."
    }
    return @($presets[$Name])
}

function ConvertTo-ConfigText {
    param([string[]]$Entry)
    $map = [ordered]@{}
    foreach ($item in @($Entry)) {
        $pair = [string]$item
        $index = $pair.IndexOf('=')
        if ($index -lt 1) { throw "Zły wpis konfiguracji '$pair' (oczekiwano klucz=wartość)." }
        $key = $pair.Substring(0, $index).Trim()
        $value = $pair.Substring($index + 1).Trim()
        if ($key -notmatch '^[A-Za-z0-9_]+$') { throw "Zły klucz konfiguracji '$key' (litery, cyfry, _)." }
        if ($value.Length -eq 0 -or $value -match '[\r\n]') { throw "Zła wartość dla klucza '$key'." }
        $map[$key] = $value
    }
    $lines = @('# wygenerowano przez tools/mf3_dev.ps1')
    foreach ($key in $map.Keys) { $lines += "$key=$($map[$key])" }
    $text = ($lines -join "`r`n") + "`r`n"
    if ([System.Text.Encoding]::UTF8.GetByteCount($text) -gt 4096) {
        throw 'Config przekracza 4096 bajtów: mostek w ogóle go wtedy nie czyta.'
    }
    return $text
}

function Invoke-ConfigCommand {
    param($Ctx)
    if (-not $Ctx.Preset -and $Ctx.Set.Count -eq 0) { throw 'config: podaj -Preset <nazwa> i/lub -Set klucz=wartość.' }
    $entries = @()
    if ($Ctx.Preset) { $entries += @(Get-PresetEntry -Name $Ctx.Preset) }
    $entries += $Ctx.Set
    $text = ConvertTo-ConfigText -Entry $entries
    $known = Get-KnownConfigKey
    foreach ($entry in $entries) {
        $key = ([string]$entry).Split('=')[0].Trim()
        if ($known -notcontains $key) { Write-Warn "klucz '$key' nie jest znany mostkowi (zostanie zignorowany)." }
    }

    if ($Ctx.File) {
        $path = Resolve-FullPath -Path $Ctx.File
        Write-Mf3Text -Ctx $Ctx -Path $path -Text $text
        Write-Info "Zapisano $path"
    } else {
        $path = $Ctx.Layout.ConfigPath
        $state = Read-State -Ctx $Ctx
        if ($null -eq $state.config) {
            Initialize-State -Ctx $Ctx -State $state
            $existed = Test-Path -LiteralPath $path
            if ($existed) {
                Copy-Mf3File -Ctx $Ctx -Source $path -Destination (Join-Path $Ctx.Layout.BackupDir 'config.txt')
                Write-Info "  kopia zapasowa config.txt: $(Join-Path $Ctx.Layout.BackupDir 'config.txt')"
            }
            $state.config = @{ existed = [bool]$existed }
        }
        Write-Mf3Text -Ctx $Ctx -Path $path -Text $text
        Save-State -Ctx $Ctx -State $state
        Write-Info "Zapisano $path"
    }
    Write-Info ($text.TrimEnd())
}

# ----------------------------------------------------------------------------------------------
# clean-logs, collect
# ----------------------------------------------------------------------------------------------

function Get-LogFile {
    param($Ctx)
    $found = @()
    if (Test-Path -LiteralPath $Ctx.Layout.Mf3Dir -PathType Container) {
        $found += @(Get-ChildItem -LiteralPath $Ctx.Layout.Mf3Dir -File |
                Where-Object { $_.Name -like '*.log' -or $_.Name -like '*.log.*' })
    }
    return $found
}

function Invoke-CleanLogsCommand {
    param($Ctx)
    $targets = @(Get-LogFile -Ctx $Ctx)
    if (Test-Path -LiteralPath $Ctx.Layout.StdoutPath -PathType Leaf) {
        $targets += @(Get-Item -LiteralPath $Ctx.Layout.StdoutPath)
    }
    if ($targets.Count -eq 0) {
        Write-Info 'Brak logów do usunięcia.'
        return
    }
    foreach ($item in $targets) {
        if ($Ctx.DryRun) {
            Write-Info "[DRY-RUN] usuń $($item.FullName) ($($item.Length) B)"
            continue
        }
        try {
            Remove-Item -LiteralPath $item.FullName -Force
            Write-Info "  usunięto $($item.FullName)"
        } catch {
            Write-Warn "nie udało się usunąć $($item.FullName) (gra działa?): $($_.Exception.Message)"
        }
    }
}

function Invoke-CollectCommand {
    param($Ctx)
    $layout = $Ctx.Layout
    $base = Join-Path $layout.DevDir 'collected'
    if ($Ctx.OutDir) { $base = Resolve-FullPath -Path $Ctx.OutDir }
    $name = (Get-Date).ToString('yyyyMMdd-HHmmss')
    if ($Ctx.Label) { $name = $name + '-' + ($Ctx.Label -replace '[^A-Za-z0-9._-]', '_') }
    $dest = Join-Path $base $name
    $suffix = 1
    while (Test-Path -LiteralPath $dest) {
        $suffix++
        $dest = Join-Path $base "$name-$suffix"
    }
    Write-Info "Zbieram do $dest"

    $logs = @(Get-LogFile -Ctx $Ctx)
    foreach ($log in $logs) {
        Copy-SharedFile -Ctx $Ctx -Source $log.FullName -Destination (Join-Path (Join-Path $dest 'mf3') $log.Name)
        if (-not $Ctx.DryRun) {
            $groups = Split-LogByPid -Line @(Read-LogLine -Path $log.FullName)
            foreach ($key in $groups.Keys) {
                $perPid = Join-Path (Join-Path $dest "pid-$key") $log.Name
                Write-Mf3Text -Ctx $Ctx -Path $perPid -Text (($groups[$key] -join "`r`n") + "`r`n")
            }
        }
    }
    if (Test-Path -LiteralPath $layout.ConfigPath -PathType Leaf) {
        Copy-SharedFile -Ctx $Ctx -Source $layout.ConfigPath -Destination (Join-Path (Join-Path $dest 'mf3') 'config.txt')
    }
    if (Test-Path -LiteralPath $layout.DevDir -PathType Container) {
        foreach ($cfg in @(Get-ChildItem -LiteralPath $layout.DevDir -File -Filter 'instance*.txt')) {
            Copy-SharedFile -Ctx $Ctx -Source $cfg.FullName -Destination (Join-Path (Join-Path $dest 'mf3') $cfg.Name)
        }
    }
    if (Test-Path -LiteralPath $layout.StdoutPath -PathType Leaf) {
        Copy-SharedFile -Ctx $Ctx -Source $layout.StdoutPath -Destination (Join-Path $dest 'stdout.txt')
    } else {
        Write-Warn "brak $($layout.StdoutPath)"
    }

    $manifest = @(
        'mf3_dev collect',
        "czas: $((Get-Date).ToString('s'))",
        "GameDir: $($Ctx.GameDir)",
        "UserDataDir: $($Ctx.UserDataDir)"
    )
    foreach ($file in @('TransportFever3.exe', 'version.dll', 'mf3_bridge.dll')) {
        $path = Join-Path $Ctx.GameDir $file
        if (Test-Path -LiteralPath $path -PathType Leaf) {
            $manifest += "$file sha256: $(Get-Sha256 -Path $path)"
        } else {
            $manifest += "${file}: brak"
        }
    }
    $state = Read-State -Ctx $Ctx
    if ($state.source) { $manifest += "źródło instalacji: $($state.source)" }
    foreach ($proc in @(Get-GameProcess -GameDir $Ctx.GameDir)) { $manifest += "proces gry: PID $($proc.Id)" }
    $manifest += "pliki logów: $($logs.Count)"
    Write-Mf3Text -Ctx $Ctx -Path (Join-Path $dest 'manifest.txt') -Text (($manifest -join "`r`n") + "`r`n")
    Write-Info "Zebrano: $($logs.Count) logów mostka, config, stdout.txt, manifest.txt."
    if (@(Get-GameProcess -GameDir $Ctx.GameDir).Count -gt 1) {
        Write-Warn 'działa kilka instancji: crash_dump\stdout.txt jest jeden dla wszystkich (nadpisuje go ostatnio wystartowana).'
    }
}

# ----------------------------------------------------------------------------------------------
# restore
# ----------------------------------------------------------------------------------------------

function Invoke-RestoreCommand {
    param($Ctx)
    $layout = $Ctx.Layout
    $state = Read-State -Ctx $Ctx
    if ($state.files.Count -eq 0 -and $state.mods.Count -eq 0 -and $null -eq $state.config) {
        Write-Info 'Nic do przywrócenia (brak zapisanego stanu).'
        return
    }
    if ($state.files.Count -gt 0) {
        Assert-GameDir -Ctx $Ctx
        Assert-StateMatchesGame -Ctx $Ctx -State $state
        Assert-GameNotRunning -Ctx $Ctx
    }

    # Najpierw sprawdzenie wszystkiego, potem zmiany.
    $problems = @()
    foreach ($entry in $state.files) {
        $target = Join-Path $Ctx.GameDir $entry.name
        if ($entry.existed) {
            $backup = Join-Path (Join-Path $layout.BackupDir 'files') $entry.name
            if (-not (Test-Path -LiteralPath $backup -PathType Leaf)) {
                $problems += "brak kopii zapasowej $backup (przywrócenie $($entry.name) niemożliwe)"
            } elseif ((Get-Sha256 -Path $backup) -ne $entry.originalSha256) {
                $problems += "kopia zapasowa $backup ma inny SHA-256 niż zapisany"
            }
        }
        if (-not $Ctx.Force -and $entry.installedSha256 -and (Test-Path -LiteralPath $target) -and
            (Get-Sha256 -Path $target) -ne $entry.installedSha256) {
            $problems += "$target zmieniony po instalacji (użyj -Force, żeby go mimo to zastąpić)"
        }
    }
    foreach ($entry in $state.mods) {
        $target = Join-Path $layout.ModsDir $entry.name
        Assert-UnderRoot -Path $target -Root $layout.ModsDir
        if ($entry.existed) {
            $backup = Join-Path (Join-Path $layout.BackupDir 'mods') $entry.name
            if (-not (Test-Path -LiteralPath $backup -PathType Container)) {
                $problems += "brak kopii zapasowej moda $backup"
            }
        }
        if (-not $Ctx.Force -and $entry.installedTreeSha256 -and (Test-Path -LiteralPath $target) -and
            (Get-TreeSha256 -Dir $target) -ne $entry.installedTreeSha256) {
            $problems += "mod $target zmieniony po instalacji (użyj -Force)"
        }
    }
    if ($state.config -and $state.config.existed -and
        -not (Test-Path -LiteralPath (Join-Path $layout.BackupDir 'config.txt') -PathType Leaf)) {
        $problems += 'brak kopii zapasowej config.txt'
    }
    if ($problems.Count -gt 0) {
        throw "restore przerwany, nic nie zmieniono:`n  - $($problems -join "`n  - ")"
    }

    if ($Ctx.DryRun) { Write-Info '[DRY-RUN] nic nie zostanie zmienione' }
    foreach ($entry in @($state.files)) {
        $target = Join-Path $Ctx.GameDir $entry.name
        if ($entry.existed) {
            Copy-Mf3File -Ctx $Ctx -Source (Join-Path (Join-Path $layout.BackupDir 'files') $entry.name) -Destination $target
            if (-not $Ctx.DryRun -and (Get-Sha256 -Path $target) -ne $entry.originalSha256) {
                throw "Weryfikacja SHA-256 po przywróceniu '$target' nie powiodła się."
            }
            Write-Info "  $($entry.name): przywrócony oryginał (SHA-256 $($entry.originalSha256))"
        } else {
            Remove-Mf3Path -Ctx $Ctx -Path $target
            Write-Info "  $($entry.name): usunięty (nie było go przed instalacją)"
        }
        $state.files = @($state.files | Where-Object { $_.name -ne $entry.name })
        Save-State -Ctx $Ctx -State $state
    }
    foreach ($entry in @($state.mods)) {
        $target = Join-Path $layout.ModsDir $entry.name
        Remove-Mf3Path -Ctx $Ctx -Path $target
        if ($entry.existed) {
            Copy-Mf3Tree -Ctx $Ctx -Source (Join-Path (Join-Path $layout.BackupDir 'mods') $entry.name) -Destination $target
            if (-not $Ctx.DryRun -and (Get-TreeSha256 -Dir $target) -ne $entry.originalTreeSha256) {
                throw "Weryfikacja przywróconego moda '$($entry.name)' nie powiodła się."
            }
            Write-Info "  mod $($entry.name): przywrócony oryginał"
        } else {
            Write-Info "  mod $($entry.name): usunięty"
        }
        $state.mods = @($state.mods | Where-Object { $_.name -ne $entry.name })
        Save-State -Ctx $Ctx -State $state
    }
    if ($state.config) {
        if ($state.config.existed) {
            Copy-Mf3File -Ctx $Ctx -Source (Join-Path $layout.BackupDir 'config.txt') -Destination $layout.ConfigPath
            Write-Info '  config.txt: przywrócony oryginał'
        } else {
            Remove-Mf3Path -Ctx $Ctx -Path $layout.ConfigPath
            Write-Info '  config.txt: usunięty (nie było go przed testem)'
        }
        $state.config = $null
        Save-State -Ctx $Ctx -State $state
    }
    if (-not $Ctx.DryRun) {
        Remove-Mf3Path -Ctx $Ctx -Path $layout.BackupDir
        Write-Info 'Przywrócono. Kopie zapasowe i stan usunięte.'
    }
}

# ----------------------------------------------------------------------------------------------
# start
# ----------------------------------------------------------------------------------------------

function Start-GameProcess {
    param([string]$ExePath, [string]$WorkDir, [hashtable]$EnvVars)
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $ExePath
    $info.WorkingDirectory = $WorkDir
    $info.UseShellExecute = $false
    if (-not $EnvVars.ContainsKey('MF3_CONFIG') -and $info.EnvironmentVariables.ContainsKey('MF3_CONFIG')) {
        $info.EnvironmentVariables.Remove('MF3_CONFIG')
    }
    foreach ($key in $EnvVars.Keys) { $info.EnvironmentVariables[$key] = [string]$EnvVars[$key] }
    $process = [System.Diagnostics.Process]::Start($info)
    return $process.Id
}

# Zwraca ścieżkę configu dla slotu albo '' (wtedy gra czyta mf3\config.txt).
function Resolve-SlotConfig {
    param($Ctx, [int]$SlotNumber, [bool]$MultiMode)
    $file = $Ctx.Config1
    $presetName = $Ctx.Preset1
    if ($SlotNumber -eq 2) {
        $file = $Ctx.Config2
        $presetName = $Ctx.Preset2
    }
    if ($file) {
        $path = Resolve-FullPath -Path $file
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Config slotu ${SlotNumber}: brak pliku '$path'." }
        return $path
    }
    if (-not $presetName -and $MultiMode) {
        $presetName = 'host'
        if ($SlotNumber -eq 2) { $presetName = 'join' }
    }
    if (-not $presetName) { return '' }
    $entries = @(Get-PresetEntry -Name $presetName)
    if ($Ctx.SyncIntercept) { $entries += 'sync_intercept=1' }
    $path = Join-Path $Ctx.Layout.DevDir "instance$SlotNumber.txt"
    Write-Mf3Text -Ctx $Ctx -Path $path -Text (ConvertTo-ConfigText -Entry $entries)
    return $path
}

function Invoke-StartCommand {
    param($Ctx)
    Assert-GameDir -Ctx $Ctx
    $multi = ($Ctx.Instances -eq 2) -or ($Ctx.Slot -gt 0)
    $slots = @(1)
    if ($Ctx.Instances -eq 2) { $slots = @(1, 2) }
    if ($Ctx.Slot -gt 0) { $slots = @($Ctx.Slot) }
    if (-not (Test-Path -LiteralPath (Join-Path $Ctx.GameDir 'version.dll'))) {
        Write-Warn 'w katalogu gry nie ma version.dll: mostek się nie załaduje (najpierw install).'
    }
    $first = $true
    foreach ($slotNumber in $slots) {
        if (-not $first -and $Ctx.DelaySeconds -gt 0 -and -not $Ctx.DryRun) { Start-Sleep -Seconds $Ctx.DelaySeconds }
        $first = $false
        $config = Resolve-SlotConfig -Ctx $Ctx -SlotNumber $slotNumber -MultiMode $multi
        $envVars = @{}
        if ($config) { $envVars['MF3_CONFIG'] = $config }
        $configText = 'mf3\config.txt'
        if ($config) { $configText = $config }
        if ($Ctx.DryRun) {
            Write-Info "[DRY-RUN] start instancji ${slotNumber}: $($Ctx.Layout.ExePath), config: $configText"
            continue
        }
        $processId = Start-GameProcess -ExePath $Ctx.Layout.ExePath -WorkDir $Ctx.GameDir -EnvVars $envVars
        Write-Info "Instancja ${slotNumber}: PID $processId, config: $configText"
    }
    if ($multi) {
        Write-Info 'Host: wczytaj zapis, potem wczytaj TEN SAM zapis w drugiej instancji. Wyjście z gry zawsze bez zapisu.'
        Write-Info 'Uwaga: crash_dump\stdout.txt jest wspólny; logi mostka mają pid= w każdej linii (collect rozdziela je po pid).'
    }
}

# ----------------------------------------------------------------------------------------------
# status
# ----------------------------------------------------------------------------------------------

function Invoke-StatusCommand {
    param($Ctx)
    $state = Read-State -Ctx $Ctx
    Write-Info "Gra: $($Ctx.GameDir)"
    Write-Info "Dane użytkownika: $($Ctx.UserDataDir)"
    foreach ($name in @('version.dll', 'mf3_bridge.dll')) {
        $path = Join-Path $Ctx.GameDir $name
        $sha = 'brak'
        if (Test-Path -LiteralPath $path -PathType Leaf) { $sha = Get-Sha256 -Path $path }
        $mark = ''
        $entry = Find-Entry -List $state.files -Name $name
        if ($null -ne $entry) {
            $mark = ' [zainstalowany przez mf3_dev, SHA zgodny]'
            if ($entry.installedSha256 -ne $sha) { $mark = ' [zainstalowany przez mf3_dev, ale ZMIENIONY od instalacji]' }
        }
        Write-Info "  ${name}: $sha$mark"
    }
    foreach ($entry in $state.mods) { Write-Info "  mod $($entry.name) (zainstalowany przez mf3_dev)" }
    if ($state.config) { Write-Info '  config.txt: modyfikowany przez mf3_dev' }
    if ($state.source) { Write-Info "Źródło: $($state.source)" }
    if ($state.files.Count -eq 0 -and $state.mods.Count -eq 0 -and $null -eq $state.config) {
        Write-Info 'Brak zapisanego stanu: mf3_dev niczego nie zainstalował.'
    }
}

# ----------------------------------------------------------------------------------------------
# Wejście
# ----------------------------------------------------------------------------------------------

function Invoke-Mf3Dev {
    param([hashtable]$Options)
    $ErrorActionPreference = 'Stop'
    Set-StrictMode -Version 2.0
    $ctx = Resolve-Option -Raw $Options
    switch ($ctx.Command) {
        'install' { Invoke-InstallCommand -Ctx $ctx }
        'config' { Invoke-ConfigCommand -Ctx $ctx }
        'clean-logs' { Invoke-CleanLogsCommand -Ctx $ctx }
        'collect' { Invoke-CollectCommand -Ctx $ctx }
        'restore' { Invoke-RestoreCommand -Ctx $ctx }
        'start' { Invoke-StartCommand -Ctx $ctx }
        'status' { Invoke-StatusCommand -Ctx $ctx }
        { $_ -in '', 'help' } { Show-Usage }
        default { throw "Nieznane polecenie '$($ctx.Command)'." }
    }
}

# Wczytanie skryptu kropką (testy Pester) tylko definiuje funkcje.
if ($MyInvocation.InvocationName -ne '.') {
    try {
        Invoke-Mf3Dev -Options @{
            Command = $Command
            GameDir = $GameDir
            UserDataDir = $UserDataDir
            Repo = $Repo
            Pr = $Pr
            Run = $Run
            From = $From
            Mod = $Mod
            Preset = $Preset
            Set = $Set
            File = $File
            OutDir = $OutDir
            Label = $Label
            Instances = $Instances
            Slot = $Slot
            Config1 = $Config1
            Config2 = $Config2
            Preset1 = $Preset1
            Preset2 = $Preset2
            SyncIntercept = $SyncIntercept
            DelaySeconds = $DelaySeconds
            DryRun = $DryRun
            Force = $Force
        }
    } catch {
        Write-Host "BŁĄD: $($_.Exception.Message)" -ForegroundColor Red
        exit 1
    }
}
