<#
.SYNOPSIS
    Automatyczne testy w grze MultiFever3: jedno polecenie uruchamia grę (1 albo 2 instancje) ze
    scenariuszem, pilnuje czasu, zbiera logi i wypisuje PASS/FAIL dla każdego punktu.

.DESCRIPTION
    Polecenia (pierwszy argument): list, run, help. Pełny opis: docs/testing/AUTOMATION.md.

    run <scenariusz|grupa|all> ... : dla każdego scenariusza
      1. generuje mod-sterownik mf3_auto_1 (tools/auto/driver) ze scenariuszem i instaluje go przez
         mf3_dev (razem z modami-sondami scenariusza),
      2. zapisuje config każdej instancji (MF3_CONFIG, mf3\dev\auto_slotN.txt),
      3. czyści logi i startuje grę: TransportFever3.exe --script "mf3_auto_1::/mf3_auto_sN.lua"
         (sterownik sam wczytuje zapis, wykonuje kroki i zamyka grę bez zapisu),
      4. czeka na zakończenie; po przekroczeniu czasu albo przy zawieszeniu robi zrzut pamięci i ubija grę,
      5. sprawdza logi (stdout.txt, bridge.log, commands.log) i pisze raport report.md + result.json.

    Z DLL: -Pr <nr> | -CiRun <id> | -From <folder|zip> instaluje artefakt (jak mf3_dev install) i po
    testach przywraca oryginały. Bez źródła używa tego, co jest już zainstalowane.

.EXAMPLE
    .\tools\mf3_auto.ps1 list
.EXAMPLE
    .\tools\mf3_auto.ps1 run S -Save "MF3_TEST"
.EXAMPLE
    .\tools\mf3_auto.ps1 run A -Pr 24 -Save "MF3_TEST_A"
#>
[CmdletBinding()]
param(
    [Parameter(Position = 0)]
    [ValidateSet('list', 'run', 'help')]
    [string]$Command,
    [Parameter(Position = 1, ValueFromRemainingArguments = $true)]
    [string[]]$Scenario,
    [string]$GameDir = 'C:\GOG Games\Transport Fever 3',
    [string]$UserDataDir,
    [string]$Repo = 'Dan1el-19/MultiFever3',
    [int]$Pr,
    [long]$CiRun,
    [string]$From,
    [string]$Save,
    [string]$OutDir,
    [double]$TimeoutScale = 1.0,
    [int]$DelaySeconds = 5,
    [switch]$FullDump,
    [switch]$NoDump,
    [switch]$Restore,
    [switch]$NoRestore,
    [switch]$DryRun
)

# Parametry zapamiętujemy PRZED wczytaniem mf3_dev.ps1: wczytanie kropką definiuje w tym zakresie
# zmienne o tych samych nazwach (-GameDir, -Pr, ...) i nadpisałoby wartości z wiersza poleceń.
$script:AutoOption = @{
    Command = $Command
    Scenario = @($Scenario | Where-Object { $_ })
    GameDir = $GameDir
    UserDataDir = $UserDataDir
    Repo = $Repo
    Pr = $Pr
    CiRun = $CiRun
    From = $From
    Save = $Save
    OutDir = $OutDir
    TimeoutScale = $TimeoutScale
    DelaySeconds = $DelaySeconds
    FullDump = [bool]$FullDump
    NoDump = [bool]$NoDump
    Restore = [bool]$Restore
    NoRestore = [bool]$NoRestore
    DryRun = [bool]$DryRun
}

. (Join-Path $PSScriptRoot 'mf3_dev.ps1')

# Ścieżki i stałe jako funkcje: $PSScriptRoot w funkcji wskazuje katalog tego skryptu także po wczytaniu
# kropką (testy), a zmienne $script: zależałyby od zakresu wczytania.
function Get-AutoRoot { return (Split-Path -Parent $PSScriptRoot) }
function Get-AutoDir { return (Join-Path $PSScriptRoot 'auto') }
function Get-AutoModId { return 'mf3_auto_1' }
function Get-AutoOpName {
    return @('mark', 'wait_event', 'wait_sec', 'wait_updates', 'wait_game_updates', 'load_save', 'reload_save',
        'set_speed', 'call', 'native', 'ipc', 'save_game', 'snapshot', 'discover', 'build', 'quit')
}

# ----------------------------------------------------------------------------------------------
# Pomocnicze
# ----------------------------------------------------------------------------------------------

function Get-AutoProp {
    param($Object, [string]$Name, $Default = $null)
    if ($null -eq $Object) { return $Default }
    if ($Object -is [System.Collections.IDictionary]) {
        if ($Object.Contains($Name)) { return $Object[$Name] }
        return $Default
    }
    $prop = $Object.PSObject.Properties[$Name]
    if ($null -eq $prop) { return $Default }
    return $prop.Value
}

function Show-AutoUsage {
    Write-Host @'
mf3_auto.ps1 <polecenie> [opcje]

  list                              Lista scenariuszy (id, grupa, liczba instancji, opis).
  run <id|grupa|all> ...            Uruchamia scenariusze: gra startuje sama, sterownik wczytuje zapis i
                                    wykonuje kroki, skrypt zbiera logi i wypisuje PASS/FAIL.
        -Save <nazwa zapisu>        Zapis do wczytania (bez tego: ostatnio użyty zapis profilu).
        -Pr <nr> | -CiRun <id> | -From <folder|zip>
                                    Najpierw zainstaluj DLL (jak mf3_dev install); po testach restore.
        -OutDir <folder>            Gdzie zapisać wyniki (domyślnie mf3\dev\auto\<data>).
        -TimeoutScale <liczba>      Mnożnik limitów czasu scenariuszy (np. 2 na wolnym PC).
        -NoDump | -FullDump         Bez zrzutu pamięci przy zawieszeniu | pełny zrzut (duży plik).
        -Restore | -NoRestore       Wymuś albo pomiń restore na końcu.
        -DryRun                     Tylko pokaż plan (nic nie uruchamia).

Wspólne: -GameDir <katalog gry>  -UserDataDir <katalog danych>
Szczegóły: docs/testing/AUTOMATION.md
'@
}

# ----------------------------------------------------------------------------------------------
# Scenariusze
# ----------------------------------------------------------------------------------------------

function Assert-AutoScenario {
    param($Scenario, [string]$Source)
    $id = Get-AutoProp -Object $Scenario -Name 'id' -Default ''
    if ($id -notmatch '^[A-Za-z0-9_]+$') { throw "Scenariusz '$Source': brak poprawnego 'id' (litery, cyfry, _)." }
    $slots = @(Get-AutoProp -Object $Scenario -Name 'slots' -Default @())
    if ($slots.Count -lt 1 -or $slots.Count -gt 2) { throw "Scenariusz '$id': 'slots' musi mieć 1 albo 2 elementy." }
    $declared = Get-AutoProp -Object $Scenario -Name 'instances' -Default $slots.Count
    if ([int]$declared -ne $slots.Count) { throw "Scenariusz '$id': 'instances' ($declared) różni się od liczby slotów ($($slots.Count))." }
    $number = 0
    foreach ($slot in $slots) {
        $number++
        $steps = @(Get-AutoProp -Object $slot -Name 'steps' -Default @())
        if ($steps.Count -lt 1) { throw "Scenariusz '$id', slot ${number}: brak kroków ('steps')." }
        $stepNumber = 0
        foreach ($step in $steps) {
            $stepNumber++
            $op = Get-AutoProp -Object $step -Name 'op' -Default ''
            if ((Get-AutoOpName) -notcontains $op) {
                throw "Scenariusz '$id', slot $number, krok ${stepNumber}: nieznany op '$op' (dozwolone: $((Get-AutoOpName) -join ', '))."
            }
        }
        foreach ($entry in @(Get-AutoProp -Object $slot -Name 'config' -Default @())) {
            if ([string]$entry -notmatch '^[A-Za-z0-9_]+=\S.*$') { throw "Scenariusz '$id', slot ${number}: zły wpis config '$entry'." }
        }
    }
    $seen = @{}
    foreach ($check in @(Get-AutoProp -Object $Scenario -Name 'checks' -Default @())) {
        $checkId = Get-AutoProp -Object $check -Name 'id' -Default ''
        if (-not $checkId) { throw "Scenariusz '$id': check bez 'id'." }
        if ($seen.ContainsKey($checkId)) { throw "Scenariusz '$id': powtórzony check '$checkId'." }
        $seen[$checkId] = $true
        $type = Get-AutoProp -Object $check -Name 'type' -Default 'log'
        if ($type -notin 'log', 'driver', 'exit', 'file', 'common') { throw "Scenariusz '$id', check '$checkId': nieznany typ '$type'." }
        $pattern = Get-AutoProp -Object $check -Name 'pattern' -Default $null
        if ($type -in 'log', 'common' -and -not $pattern) { throw "Scenariusz '$id', check '$checkId': brak 'pattern'." }
        if ($type -eq 'file' -and -not (Get-AutoProp -Object $check -Name 'glob' -Default '')) {
            throw "Scenariusz '$id', check '$checkId': brak 'glob'."
        }
        if ($type -eq 'driver' -and -not (Get-AutoProp -Object $check -Name 'ev' -Default '')) {
            throw "Scenariusz '$id', check '$checkId': brak 'ev'."
        }
    }
}

# Plik .sav o nazwie z -Save w folderze zapisów gry (<UserDataDir>\save, także podfoldery; najnowszy).
# Brak nazwy albo pliku: pusty wynik. [STAT]: układ folderu wg resync_bridge.cpp (default_save_dir).
function Find-AutoSaveFile {
    param([string]$UserDataDir, [string]$Name)
    if (-not $Name) { return '' }
    $stem = $Name
    if ($stem -like '*.sav') { $stem = $stem.Substring(0, $stem.Length - 4) }
    $dir = Join-Path $UserDataDir 'save'
    if (-not (Test-Path -LiteralPath $dir -PathType Container)) { return '' }
    $hit = @(Get-ChildItem -LiteralPath $dir -Filter "$stem.sav" -File -Recurse -ErrorAction SilentlyContinue |
            Sort-Object LastWriteTime -Descending)
    if ($hit.Count -eq 0) { return '' }
    return $hit[0].FullName
}

# Znacznik {SAVE_PATH} w wpisie config (np. sync_save={SAVE_PATH}) = pełna ścieżka zapisu z -Save.
# Bez znalezionego pliku wpis jest pomijany (z ostrzeżeniem): bridge liczy wtedy zapis jako NIEZWERYFIKOWANY.
function Resolve-AutoConfigEntry {
    param([string[]]$Entry, [string]$SavePath = '')
    $out = @()
    foreach ($item in @($Entry)) {
        if ($item -notlike '*{SAVE_PATH}*') { $out += $item; continue }
        if (-not $SavePath) {
            Write-Warn "config '$item': brak pliku zapisu z -Save (szukano w <UserDataDir>\save); wpis pominięty, zapis niezweryfikowany."
            continue
        }
        $out += $item.Replace('{SAVE_PATH}', $SavePath)
    }
    return $out
}

function Read-AutoScenario {
    param([string]$Path)
    $text = [System.IO.File]::ReadAllText($Path, [System.Text.Encoding]::UTF8)
    $scenario = $text | ConvertFrom-Json
    Assert-AutoScenario -Scenario $scenario -Source $Path
    return $scenario
}

function Get-AutoScenarioList {
    param([string]$Dir = (Join-Path (Get-AutoDir) 'scenarios'))
    $list = @()
    foreach ($file in @(Get-ChildItem -LiteralPath $Dir -Filter '*.json' -File | Sort-Object Name)) {
        $list += Read-AutoScenario -Path $file.FullName
    }
    return $list
}

function Select-AutoScenario {
    param($All, [string[]]$Name)
    if (@($Name).Count -eq 0) { throw 'run: podaj scenariusz, grupę albo "all" (lista: mf3_auto.ps1 list).' }
    $picked = @()
    foreach ($wanted in @($Name)) {
        $found = @()
        if ($wanted -eq 'all') {
            $found = @($All)
        } else {
            $found = @($All | Where-Object {
                    ([string]$_.id -eq $wanted) -or ([string](Get-AutoProp -Object $_ -Name 'group' -Default '') -eq $wanted)
                })
        }
        if ($found.Count -eq 0) { throw "Nie ma scenariusza ani grupy '$wanted' (lista: mf3_auto.ps1 list)." }
        foreach ($item in $found) {
            if (-not ($picked | Where-Object { $_.id -eq $item.id })) { $picked += $item }
        }
    }
    return $picked
}

function Invoke-AutoListCommand {
    $all = @(Get-AutoScenarioList)
    foreach ($item in $all) {
        $group = Get-AutoProp -Object $item -Name 'group' -Default '-'
        $count = @($item.slots).Count
        Write-Info ('{0,-12} grupa {1,-2} instancje {2}  {3}' -f $item.id, $group, $count, $item.title)
        foreach ($need in @(Get-AutoProp -Object $item -Name 'needs' -Default @())) { Write-Info "               wymaga: $need" }
    }
}

# ----------------------------------------------------------------------------------------------
# Generowanie sterownika
# ----------------------------------------------------------------------------------------------

function ConvertTo-LuaString {
    param([string]$Text)
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.Append('"')
    foreach ($ch in $Text.ToCharArray()) {
        $code = [int]$ch
        if ($ch -eq '\') { [void]$sb.Append('\\') }
        elseif ($ch -eq '"') { [void]$sb.Append('\"') }
        elseif ($code -eq 10) { [void]$sb.Append('\n') }
        elseif ($code -eq 13) { [void]$sb.Append('\r') }
        elseif ($code -lt 32 -or $code -eq 127) { [void]$sb.Append('\' + $code.ToString('000')) }
        else { [void]$sb.Append($ch) }
    }
    [void]$sb.Append('"')
    return $sb.ToString()
}

function ConvertTo-LuaLiteral {
    param($Value)
    if ($null -eq $Value) { return 'nil' }
    if ($Value -is [bool]) { if ($Value) { return 'true' } else { return 'false' } }
    if ($Value -is [string]) { return ConvertTo-LuaString -Text $Value }
    if ($Value -is [int] -or $Value -is [long] -or $Value -is [double] -or $Value -is [decimal] -or
        $Value -is [single] -or $Value -is [int16] -or $Value -is [byte]) {
        return [string]::Format([System.Globalization.CultureInfo]::InvariantCulture, '{0}', $Value)
    }
    if ($Value -is [System.Collections.IDictionary]) {
        $parts = @()
        foreach ($key in $Value.Keys) {
            $parts += ('[' + (ConvertTo-LuaString -Text ([string]$key)) + '] = ' + (ConvertTo-LuaLiteral -Value $Value[$key]))
        }
        return '{ ' + ($parts -join ', ') + ' }'
    }
    if ($Value -is [System.Management.Automation.PSCustomObject]) {
        $parts = @()
        foreach ($prop in $Value.PSObject.Properties) {
            $parts += ('[' + (ConvertTo-LuaString -Text $prop.Name) + '] = ' + (ConvertTo-LuaLiteral -Value $prop.Value))
        }
        return '{ ' + ($parts -join ', ') + ' }'
    }
    if ($Value -is [System.Collections.IEnumerable]) {
        $items = @()
        foreach ($item in $Value) { $items += (ConvertTo-LuaLiteral -Value $item) }
        return '{ ' + ($items -join ', ') + ' }'
    }
    throw "ConvertTo-LuaLiteral: nieobsługiwany typ $($Value.GetType().FullName)."
}

# Wstawia literał scenariusza między znaczniki w szablonie sterownika.
function New-AutoDriverSource {
    param([string]$Template, [string]$ScenarioLiteral)
    $beginMark = '--[[MF3_AUTO_SCENARIO_BEGIN]]'
    $endMark = '--[[MF3_AUTO_SCENARIO_END]]'
    $begin = $Template.IndexOf($beginMark, [System.StringComparison]::Ordinal)
    $end = $Template.IndexOf($endMark, [System.StringComparison]::Ordinal)
    if ($begin -lt 0 -or $end -lt $begin) { throw 'Szablon sterownika nie ma znaczników MF3_AUTO_SCENARIO_BEGIN/END.' }
    return $Template.Substring(0, $begin) + $beginMark + ' ' + $ScenarioLiteral + ' ' + $endMark +
        $Template.Substring($end + $endMark.Length)
}

# Scenariusz jednego slotu jako tabela dla sterownika. -Save wstawiane do load_save bez nazwy.
function New-AutoSlotScenario {
    param($Scenario, [int]$SlotNumber, [string]$RunId, [string]$Save, [double]$TimeoutScale)
    $slot = @($Scenario.slots)[$SlotNumber - 1]
    $steps = @()
    foreach ($step in @($slot.steps)) {
        $copy = [ordered]@{}
        foreach ($prop in $step.PSObject.Properties) { $copy[$prop.Name] = $prop.Value }
        if ($copy['op'] -in 'load_save', 'reload_save' -and $Save -and -not $copy.Contains('name')) { $copy['name'] = $Save }
        $steps += , $copy
    }
    $limit = [double](Get-AutoProp -Object $Scenario -Name 'timeoutSec' -Default 900) * $TimeoutScale
    return [ordered]@{
        run_id = $RunId
        slot = $SlotNumber
        title = [string]$Scenario.title
        hb_sec = 5
        # limit wewnętrzny sterownika jest nieco krótszy niż limit orkiestratora, żeby gra wyszła sama
        max_total_sec = [math]::Max(30, [math]::Floor($limit - 20))
        steps = $steps
    }
}

# Tworzy folder moda <Root>\mf3_auto_1 z plikami moda i sterownikiem per slot.
function New-AutoStagingMod {
    param([string]$Root, [string]$Template, $Scenario, [string]$RunId, [string]$Save, [double]$TimeoutScale)
    $mod = Join-Path $Root (Get-AutoModId)
    if (Test-Path -LiteralPath $mod) { Remove-Item -LiteralPath $mod -Recurse -Force }
    New-Item -ItemType Directory -Force -Path (Join-Path $mod 'content'), (Join-Path $mod '_metadata') | Out-Null
    $static = Join-Path (Get-AutoDir) 'mod'
    Copy-Item -LiteralPath (Join-Path $static 'mod.json') -Destination (Join-Path $mod 'mod.json')
    Copy-Item -LiteralPath (Join-Path $static '_metadata/modinfo.json') -Destination (Join-Path $mod '_metadata/modinfo.json')
    Copy-Item -LiteralPath (Join-Path $static 'content/mod.script.lua') -Destination (Join-Path $mod 'content/mod.script.lua')
    $utf8 = New-Object System.Text.UTF8Encoding($false)
    for ($n = 1; $n -le @($Scenario.slots).Count; $n++) {
        $table = New-AutoSlotScenario -Scenario $Scenario -SlotNumber $n -RunId $RunId -Save $Save -TimeoutScale $TimeoutScale
        $source = New-AutoDriverSource -Template $Template -ScenarioLiteral (ConvertTo-LuaLiteral -Value $table)
        [System.IO.File]::WriteAllText((Join-Path $mod "content/mf3_auto_s$n.lua"), $source, $utf8)
    }
    return $mod
}

# ----------------------------------------------------------------------------------------------
# Logi i zdarzenia sterownika
# ----------------------------------------------------------------------------------------------

function Get-AutoMarkerEvent {
    param([string[]]$Line)
    $events = New-Object System.Collections.Generic.List[object]
    foreach ($text in @($Line)) {
        if ($null -eq $text) { continue }
        $index = $text.IndexOf('MF3AUTO ', [System.StringComparison]::Ordinal)
        if ($index -lt 0) { continue }
        $body = $text.Substring($index + 8)
        if ($body -notmatch '^run=(\S+) slot=(\d+) t=(\S+) ev=(\S+)(.*)$') { continue }
        $runId = $Matches[1]
        $slotNumber = [int]$Matches[2]
        $seconds = 0.0
        [void][double]::TryParse($Matches[3], [System.Globalization.NumberStyles]::Float,
            [System.Globalization.CultureInfo]::InvariantCulture, [ref]$seconds)
        $name = $Matches[4]
        $rest = $Matches[5].Trim()
        $fields = @{}
        foreach ($m in [regex]::Matches($rest, '(\S+?)=(\S*)')) { $fields[$m.Groups[1].Value] = $m.Groups[2].Value }
        $events.Add([pscustomobject]@{ Run = $runId; Slot = $slotNumber; T = $seconds; Ev = $name; Rest = $rest; Fields = $fields; Raw = $text })
    }
    return $events.ToArray()
}

# Zdarzenia sterownika z dwóch źródeł: stdout.txt (wspólny dla obu instancji, linie mogą ginąć) i
# bridge.log (wiersze "auto tid=N: MF3AUTO ...", wysyłane przez IPC "auto.log:", osobne dla każdej
# instancji dzięki pid). Ta sama linia z obu źródeł liczy się raz; wynik posortowany po slocie i czasie.
function Get-AutoDriverEvent {
    param([hashtable]$Logs)
    $all = New-Object System.Collections.Generic.List[object]
    $all.AddRange([object[]]@(Get-AutoMarkerEvent -Line @($Logs['stdout.txt'])))
    $fromBridge = @(@($Logs['bridge.log']) | Where-Object { $_ -like '*MF3AUTO *' })
    $all.AddRange([object[]]@(Get-AutoMarkerEvent -Line $fromBridge))
    $seen = @{}
    $keyed = New-Object System.Collections.Generic.List[object]
    $index = 0
    foreach ($entry in $all) {
        $key = "$($entry.Run)|$($entry.Slot)|$($entry.T)|$($entry.Ev)|$($entry.Rest)"
        if ($seen.ContainsKey($key)) { continue }
        $seen[$key] = $true
        $keyed.Add([pscustomobject]@{ Slot = $entry.Slot; T = $entry.T; Index = $index; Entry = $entry })
        $index++
    }
    return @($keyed | Sort-Object -Property Slot, T, Index | ForEach-Object { $_.Entry })
}

function Read-AutoTailLine {
    param([string]$Path, [int]$Bytes = 65536)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return @() }
    try {
        $stream = New-Object System.IO.FileStream($Path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read,
            [System.IO.FileShare]::ReadWrite)
        try {
            $start = [math]::Max(0, $stream.Length - $Bytes)
            [void]$stream.Seek($start, [System.IO.SeekOrigin]::Begin)
            $reader = New-Object System.IO.StreamReader($stream, [System.Text.Encoding]::UTF8)
            $text = $reader.ReadToEnd()
        } finally {
            $stream.Dispose()
        }
        return @($text -split "`r?`n")
    } catch {
        return @()
    }
}

# Ścieżki plików jednego logu mostu, od najstarszych: bridge.log i commands.log (rotacja .1 pierwsza).
# Od D-52 most pisze commands_<pid>.log osobno dla każdego procesu (dwie instancje nie gubią już
# wierszy); stary commands.log też jest czytany (build sprzed zmiany). Wiersze mają prefiks pid,
# więc Split-LogByPid rozdziela je jak dawniej.
function Get-AutoLogPath {
    param([string]$Dir, [string]$Name)
    $bases = @($Name)
    if ($Name -eq 'commands.log' -and (Test-Path -LiteralPath $Dir -PathType Container)) {
        $found = @(Get-ChildItem -LiteralPath $Dir -File -ErrorAction SilentlyContinue |
                Where-Object { $_.Name -match '^commands_\d+\.log(\.1)?$' } |
                ForEach-Object { $_.Name -replace '\.1$', '' } |
                Sort-Object -Unique)
        $bases += $found
    }
    $paths = @()
    foreach ($base in $bases) {
        foreach ($file in @("$base.1", $base)) {
            $path = Join-Path $Dir $file
            if (Test-Path -LiteralPath $path -PathType Leaf) { $paths += $path }
        }
    }
    return $paths
}

# Wczytuje logi scenariusza: stdout.txt oraz mf3\bridge.log i mf3\commands.log (patrz Get-AutoLogPath).
function Read-AutoLogSet {
    param($Ctx)
    $logs = @{ 'stdout.txt' = @(); 'bridge.log' = @(); 'commands.log' = @() }
    if (Test-Path -LiteralPath $Ctx.Layout.StdoutPath -PathType Leaf) {
        $logs['stdout.txt'] = @(Read-LogLine -Path $Ctx.Layout.StdoutPath)
    }
    foreach ($name in @('bridge.log', 'commands.log')) {
        $lines = @()
        foreach ($path in @(Get-AutoLogPath -Dir $Ctx.Layout.Mf3Dir -Name $name)) {
            $lines += @(Read-LogLine -Path $path)
        }
        $logs[$name] = $lines
    }
    return $logs
}

function Get-AutoSlotLine {
    param([hashtable]$Logs, [string]$File, $Slot, [hashtable]$Pids)
    $lines = @()
    if ($Logs.ContainsKey($File)) { $lines = @($Logs[$File]) }
    if ("$Slot" -eq 'any' -or $File -eq 'stdout.txt') { return $lines }
    $groups = Split-LogByPid -Line $lines
    $pidText = ''
    if ($Pids.ContainsKey("$Slot")) { $pidText = "$($Pids["$Slot"])" }
    if ($pidText -and $groups.ContainsKey($pidText)) { return @($groups[$pidText]) }
    return @()
}

# ----------------------------------------------------------------------------------------------
# Sprawdzanie punktów
# ----------------------------------------------------------------------------------------------

# Typy punktów (pole 'type'): log | driver | exit | file | common.
#   file:   pliki w folderze (dir: mf3 | userdata, sub: podfolder, glob, recurse, nonempty), tylko zmienione
#           po starcie scenariusza (Since); wymaga Dirs (UserData, Mf3).
#   common: jak log, ale 'pattern' ma nazwane grupy (?<nazwa>...); liczy wartości grup (np. tick i seq)
#           występujące w KAŻDEJ instancji (dwie instancje: ten sam autozapis, ten sam tick).
function Test-AutoCheck {
    param($Check, [hashtable]$Logs, [hashtable]$Pids, $Events, [hashtable]$ExitCodes, [int]$Instances,
        [hashtable]$Dirs = @{}, $Since = $null)
    $id = [string]$Check.id
    $title = [string](Get-AutoProp -Object $Check -Name 'title' -Default $id)
    $type = [string](Get-AutoProp -Object $Check -Name 'type' -Default 'log')
    $level = [string](Get-AutoProp -Object $Check -Name 'level' -Default 'fail')
    $note = [string](Get-AutoProp -Object $Check -Name 'note' -Default '')
    $slotSpec = Get-AutoProp -Object $Check -Name 'slot' -Default 'any'
    $min = Get-AutoProp -Object $Check -Name 'min' -Default $null
    $max = Get-AutoProp -Object $Check -Name 'max' -Default $null
    if ($null -eq $min) { if ($null -ne $max) { $min = 0 } else { $min = 1 } }
    $count = 0
    $evidence = ''
    $reason = ''

    if ($type -eq 'exit') {
        $code = [int](Get-AutoProp -Object $Check -Name 'code' -Default 0)
        $key = "$slotSpec"
        if ($key -eq 'any') { $key = '1' }
        if ($ExitCodes.ContainsKey($key) -and $null -ne $ExitCodes[$key]) {
            $count = 1
            $evidence = "kod wyjścia slotu ${key}: $($ExitCodes[$key])"
            $ok = ([int]$ExitCodes[$key] -eq $code)
        } else {
            $ok = $false
            $evidence = "slot $key nie zakończył się sam (ubity albo nie wystartował)"
        }
    } elseif ($type -eq 'file') {
        $base = ''
        if ((Get-AutoProp -Object $Check -Name 'dir' -Default 'mf3') -eq 'userdata') {
            if ($Dirs.ContainsKey('UserData')) { $base = [string]$Dirs['UserData'] }
        } elseif ($Dirs.ContainsKey('Mf3')) {
            $base = [string]$Dirs['Mf3']
        }
        $sub = [string](Get-AutoProp -Object $Check -Name 'sub' -Default '')
        if ($base -and $sub) { $base = Join-Path $base $sub }
        $found = @()
        if ($base -and (Test-Path -LiteralPath $base -PathType Container)) {
            $recurse = [bool](Get-AutoProp -Object $Check -Name 'recurse' -Default $false)
            $found = @(Get-ChildItem -LiteralPath $base -Filter ([string]$Check.glob) -File -Recurse:$recurse -ErrorAction SilentlyContinue)
            if ($null -ne $Since) { $found = @($found | Where-Object { $_.LastWriteTime -ge $Since }) }
            if ([bool](Get-AutoProp -Object $Check -Name 'nonempty' -Default $false)) { $found = @($found | Where-Object { $_.Length -gt 0 }) }
        } else {
            $evidence = "brak folderu: $base"
        }
        $count = $found.Count
        if ($count -gt 0) { $evidence = (@($found | ForEach-Object { "$($_.Name) ($($_.Length) B)" }) -join ', ') }
        $ok = ($count -ge [int]$min)
        if ($null -ne $max -and $count -gt [int]$max) { $ok = $false }
    } elseif ($type -eq 'common') {
        $file = [string](Get-AutoProp -Object $Check -Name 'file' -Default 'bridge.log')
        $regex = [string]$Check.pattern
        $sets = @()
        $slots = @(1)
        if ($Instances -gt 1) { $slots = @(1, 2) }
        foreach ($n in $slots) {
            $keys = @()
            foreach ($line in @(Get-AutoSlotLine -Logs $Logs -File $file -Slot $n -Pids $Pids)) {
                $m = [regex]::Match([string]$line, $regex)
                if (-not $m.Success) { continue }
                $parts = @()
                foreach ($group in @($m.Groups | Where-Object { $_.Name -notmatch '^\d+$' } | Sort-Object Name)) {
                    $parts += "$($group.Name)=$($group.Value)"
                }
                $keys += ($parts -join ' ')
            }
            $sets += , @($keys | Select-Object -Unique)
        }
        $common = @($sets[0])
        for ($i = 1; $i -lt $sets.Count; $i++) { $common = @($common | Where-Object { $sets[$i] -contains $_ }) }
        $count = $common.Count
        if ($count -gt 0) {
            $evidence = [string]$common[0]
        } else {
            $evidence = 'wartości: ' + ((0..($sets.Count - 1) | ForEach-Object { "slot $($_ + 1): $(@($sets[$_]).Count)" }) -join ', ') + '; wspólnych 0'
        }
        $ok = ($count -ge [int]$min)
        if ($null -ne $max -and $count -gt [int]$max) { $ok = $false }
    } else {
        $matched = @()
        if ($type -eq 'driver') {
            if ($Instances -gt 1) {
                # stdout.txt jest jeden dla obu instancji: część linii sterownika może zniknąć
                if ($level -eq 'fail') { $level = 'warn' }
                $note = ($note + ' (stdout.txt wspólny dla instancji: linie sterownika mogą być niepełne)').Trim()
            }
            $evName = [string]$Check.ev
            $pattern = [string](Get-AutoProp -Object $Check -Name 'match' -Default '')
            foreach ($entry in @($Events)) {
                if ($entry.Ev -ne $evName) { continue }
                if ("$slotSpec" -notin 'any', 'all' -and $entry.Slot -ne [int]$slotSpec) { continue }
                if ($pattern -and $entry.Rest -notmatch $pattern) { continue }
                $matched += $entry.Raw
            }
        } else {
            $file = [string](Get-AutoProp -Object $Check -Name 'file' -Default 'bridge.log')
            $regex = [string]$Check.pattern
            if ("$slotSpec" -eq 'all') {
                $slots = @(1)
                if ($Instances -gt 1) { $slots = @(1, 2) }
                $perSlot = @()
                foreach ($n in $slots) {
                    $lines = @(Get-AutoSlotLine -Logs $Logs -File $file -Slot $n -Pids $Pids)
                    $hits = @($lines | Where-Object { $_ -match $regex })
                    if ($hits.Count -eq 0) { $reason = "slot $n bez trafień" }
                    $perSlot += $hits
                }
                $matched = $perSlot
                if ($reason) { $matched = @() }
            } else {
                $lines = @(Get-AutoSlotLine -Logs $Logs -File $file -Slot $slotSpec -Pids $Pids)
                if ($lines.Count -eq 0 -and $Logs.ContainsKey($file) -and @($Logs[$file]).Count -eq 0) {
                    $reason = "brak pliku lub pusty $file"
                }
                $matched = @($lines | Where-Object { $_ -match $regex })
            }
        }
        $count = $matched.Count
        if ($count -gt 0) { $evidence = [string]$matched[0] }
        $ok = ($count -ge [int]$min)
        if ($null -ne $max -and $count -gt [int]$max) { $ok = $false }
        if ($reason -and -not $evidence) { $evidence = $reason }
    }
    if ($evidence.Length -gt 220) { $evidence = $evidence.Substring(0, 220) + '...' }

    $status = 'PASS'
    if ($level -eq 'info') {
        $status = 'INFO'
    } elseif (-not $ok) {
        if ($level -eq 'warn') { $status = 'WARN' } else { $status = 'FAIL' }
    }
    return [pscustomobject]@{ Id = $id; Title = $title; Status = $status; Count = $count; Evidence = $evidence; Note = $note }
}

# Punkty wspólne dla każdego scenariusza: sterownik wystartował, scenariusz się skończył, gra nie padła.
function Get-AutoImplicitResult {
    param($Events, $Wait, [int]$Instances, [string[]]$NewCrashFile)
    $results = @()
    $startLevel = 'FAIL'
    if ($Instances -gt 1) { $startLevel = 'WARN' }
    $starts = @($Events | Where-Object { $_.Ev -eq 'START' })
    $startStatus = 'PASS'
    if ($starts.Count -eq 0) { $startStatus = $startLevel }
    $startEvidence = 'brak linii MF3AUTO ev=START: --script nie uruchomił sterownika (zły URI moda, mod nie wczytany?)'
    if ($starts.Count -gt 0) { $startEvidence = [string]$starts[0].Raw }
    $results += [pscustomobject]@{ Id = 'G.start'; Title = 'sterownik wystartował (--script)'; Status = $startStatus
        Count = $starts.Count; Evidence = $startEvidence; Note = '' }

    $dones = @($Events | Where-Object { $_.Ev -eq 'DONE' })
    $doneStatus = 'PASS'
    $doneEvidence = ''
    if ($dones.Count -gt 0) {
        $doneEvidence = [string]$dones[0].Raw
        $badDone = @($dones | Where-Object { $_.Fields.ContainsKey('result') -and $_.Fields['result'] -ne 'ok' })
        if ($badDone.Count -gt 0) {
            $doneStatus = 'WARN'
            $doneEvidence = [string]$badDone[0].Raw
        }
    } else {
        $doneStatus = $startLevel
        $doneEvidence = 'brak ev=DONE (scenariusz nie dobiegł końca albo linie zniknęły)'
    }
    $results += [pscustomobject]@{ Id = 'G.finish'; Title = 'scenariusz dobiegł końca (DONE, wszystkie kroki ok)'; Status = $doneStatus
        Count = $dones.Count; Evidence = $doneEvidence; Note = 'WARN = część kroków nie wykonała się (patrz ev=STEP_DONE w driver.txt)' }

    $reason = [string](Get-AutoProp -Object $Wait -Name 'Reason' -Default 'exited')
    $badExit = @()
    $exitCodes = Get-AutoProp -Object $Wait -Name 'ExitCodes' -Default @{}
    foreach ($key in @($exitCodes.Keys)) {
        if ($null -ne $exitCodes[$key] -and [int]$exitCodes[$key] -ne 0) { $badExit += "slot $key kod $($exitCodes[$key])" }
    }
    $procStatus = 'PASS'
    $procEvidence = 'gra zakończyła się sama, kod wyjścia 0'
    if ($reason -ne 'exited') {
        $procStatus = 'FAIL'
        $procEvidence = "gra nie zakończyła się sama: $reason (po $([int](Get-AutoProp -Object $Wait -Name 'ElapsedSec' -Default 0)) s)"
    } elseif ($badExit.Count -gt 0) {
        $procStatus = 'FAIL'
        $procEvidence = 'kod wyjścia różny od 0: ' + ($badExit -join ', ') + ' (awaria?)'
    }
    $results += [pscustomobject]@{ Id = 'G.process'; Title = 'brak awarii, zawieszenia i przekroczenia czasu'; Status = $procStatus
        Count = 0; Evidence = $procEvidence; Note = '' }

    $restarts = @($Events | Where-Object { $_.Ev -eq 'RESTART_DETECTED' })
    $restartStatus = 'PASS'
    $restartEvidence = 'sterownik nie został uruchomiony ponownie'
    if ($restarts.Count -gt 0) {
        $restartStatus = 'WARN'
        $restartEvidence = [string]$restarts[0].Raw
    }
    $results += [pscustomobject]@{ Id = 'G.restart'; Title = 'stan --script przeżył zmianę świata'; Status = $restartStatus
        Count = $restarts.Count; Evidence = $restartEvidence
        Note = 'WARN = po przeładowaniu świata stan --script powstał od nowa, scenariusz został przerwany' }

    $crashStatus = 'PASS'
    $crashEvidence = 'brak nowych plików w crash_dump'
    if (@($NewCrashFile).Count -gt 0) {
        $crashStatus = 'FAIL'
        $crashEvidence = 'nowe pliki w crash_dump: ' + (@($NewCrashFile) -join ', ')
    }
    $results += [pscustomobject]@{ Id = 'G.crashdump'; Title = 'gra nie zostawiła zrzutu awarii'; Status = $crashStatus
        Count = @($NewCrashFile).Count; Evidence = $crashEvidence; Note = '' }
    return $results
}

function Get-AutoVerdict {
    param($Result)
    $failed = @($Result | Where-Object { $_.Status -eq 'FAIL' })
    if ($failed.Count -gt 0) { return 'FAIL' }
    return 'PASS'
}

# ----------------------------------------------------------------------------------------------
# Raport
# ----------------------------------------------------------------------------------------------

function ConvertTo-AutoTableCell {
    param([string]$Text)
    if ($null -eq $Text) { return '' }
    return ($Text -replace '\|', '\|' -replace "[\r\n]+", ' ')
}

function Format-AutoReport {
    param($Scenario, $Result, $Wait, [string]$Verdict, [string]$Save, [string[]]$Manual, [string]$Started)
    $lines = @()
    $lines += "# Test w grze: $($Scenario.id) - $($Scenario.title)"
    $lines += ''
    $lines += "**Werdykt: $Verdict** ($((@($Result | Where-Object { $_.Status -eq 'PASS' })).Count) PASS, " +
        "$((@($Result | Where-Object { $_.Status -eq 'FAIL' })).Count) FAIL, " +
        "$((@($Result | Where-Object { $_.Status -eq 'WARN' })).Count) WARN, " +
        "$((@($Result | Where-Object { $_.Status -eq 'INFO' })).Count) INFO)"
    $lines += ''
    $saveText = '(ostatnio użyty zapis profilu)'
    if ($Save) { $saveText = $Save }
    $lines += "- start: $Started"
    $lines += "- zapis: $saveText"
    $lines += "- zakończenie: $(Get-AutoProp -Object $Wait -Name 'Reason' -Default '?'), czas $([int](Get-AutoProp -Object $Wait -Name 'ElapsedSec' -Default 0)) s"
    $lines += ''
    $lines += '| Punkt | Status | Opis | Dowód |'
    $lines += '| :--- | :--- | :--- | :--- |'
    foreach ($item in @($Result)) {
        $desc = ConvertTo-AutoTableCell -Text $item.Title
        if ($item.Note) { $desc = $desc + ' (' + (ConvertTo-AutoTableCell -Text $item.Note) + ')' }
        $lines += "| $($item.Id) | $($item.Status) | $desc | $(ConvertTo-AutoTableCell -Text $item.Evidence) |"
    }
    $manualList = @($Manual | Where-Object { $_ })
    if ($manualList.Count -gt 0) {
        $lines += ''
        $lines += '## Zostaje do ręcznego sprawdzenia'
        $lines += ''
        foreach ($m in $manualList) { $lines += "- $m" }
    }
    $lines += ''
    return ($lines -join "`r`n")
}

# ----------------------------------------------------------------------------------------------
# Uruchomienie i pilnowanie gry
# ----------------------------------------------------------------------------------------------

function Start-AutoInstance {
    param([string]$ExePath, [string]$WorkDir, [string]$ConfigPath, [string]$ScriptUri)
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $ExePath
    $info.WorkingDirectory = $WorkDir
    $info.UseShellExecute = $false
    # --script musi być pierwszym argumentem (docs/spike_40444.md §11)
    $info.Arguments = '--script "' + $ScriptUri + '"'
    if ($ConfigPath) { $info.EnvironmentVariables['MF3_CONFIG'] = $ConfigPath }
    elseif ($info.EnvironmentVariables.ContainsKey('MF3_CONFIG')) { $info.EnvironmentVariables.Remove('MF3_CONFIG') }
    return [System.Diagnostics.Process]::Start($info)
}

function Save-AutoMiniDump {
    param($Process, [string]$Path, [bool]$Full)
    if (-not ('Mf3DumpNative' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class Mf3DumpNative {
    [DllImport("dbghelp.dll", SetLastError = true)]
    private static extern bool MiniDumpWriteDump(IntPtr process, uint processId, SafeFileHandle file, uint dumpType,
        IntPtr exception, IntPtr userStream, IntPtr callback);
    public static bool Write(IntPtr process, uint processId, string path, uint dumpType) {
        using (var fs = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None)) {
            return MiniDumpWriteDump(process, processId, fs.SafeFileHandle, dumpType, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
        }
    }
}
'@
    }
    # 0x2 = MiniDumpWithFullMemory; 0x1125 = DataSegs + HandleData + ThreadInfo + ProcessThreadData + UnloadedModules
    $type = [uint32]0x1125
    if ($Full) { $type = [uint32]0x2 }
    $parent = Split-Path -Parent $Path
    if (-not (Test-Path -LiteralPath $parent)) { New-Item -ItemType Directory -Force -Path $parent | Out-Null }
    $ok = [Mf3DumpNative]::Write($Process.Handle, [uint32]$Process.Id, $Path, $type)
    return [bool]$ok
}

function Get-AutoNewCrashFile {
    param($Ctx, [datetime]$Since)
    $dir = Split-Path -Parent $Ctx.Layout.StdoutPath
    if (-not (Test-Path -LiteralPath $dir -PathType Container)) { return @() }
    $names = @()
    foreach ($file in @(Get-ChildItem -LiteralPath $dir -File -ErrorAction SilentlyContinue)) {
        if ($file.Name -eq 'stdout.txt') { continue }
        if ($file.LastWriteTime -ge $Since) { $names += $file.Name }
    }
    return $names
}

# Czeka, aż wszystkie instancje wyjdą. Zwraca @{ Reason; ElapsedSec; ExitCodes; Dumps }.
# Reason: exited | timeout | stall | hang.
function Wait-AutoRun {
    param($Instances, $Ctx, [int]$TimeoutSec, [int]$StallSec, [string]$DumpDir, [bool]$MakeDump, [bool]$FullDump, [int]$PollSeconds = 2)
    $started = Get-Date
    $lastSize = -1
    $lastActivity = Get-Date
    $lastProgress = Get-Date
    $reason = 'exited'
    $dumps = @()
    while ($true) {
        $files = @($Ctx.Layout.StdoutPath) + @(Get-AutoLogPath -Dir $Ctx.Layout.Mf3Dir -Name 'bridge.log') + @(Get-AutoLogPath -Dir $Ctx.Layout.Mf3Dir -Name 'commands.log')
        $alive = @($Instances | Where-Object { -not $_.Process.HasExited })
        if ($alive.Count -eq 0) { break }
        $now = Get-Date
        $elapsed = ($now - $started).TotalSeconds
        $size = 0
        foreach ($path in $files) {
            if (Test-Path -LiteralPath $path -PathType Leaf) {
                try { $size += (Get-Item -LiteralPath $path).Length } catch { $size += 0 }
            }
        }
        if ($size -ne $lastSize) {
            $lastSize = $size
            $lastActivity = $now
        }
        $stalled = (($now - $lastActivity).TotalSeconds -gt $StallSec)
        if ($elapsed -gt $TimeoutSec) { $reason = 'timeout' }
        elseif ($stalled) {
            $reason = 'stall'
            $unresponsive = @($alive | Where-Object { -not $_.Process.Responding })
            if ($unresponsive.Count -gt 0) { $reason = 'hang' }
        }
        if ($reason -ne 'exited') {
            foreach ($instance in $alive) {
                if ($MakeDump) {
                    $path = Join-Path $DumpDir "${reason}_slot$($instance.Slot).dmp"
                    $done = $false
                    try { $done = Save-AutoMiniDump -Process $instance.Process -Path $path -Full $FullDump } catch { $done = $false }
                    if ($done) { $dumps += $path } else { Write-Warn "nie udało się zrobić zrzutu pamięci slotu $($instance.Slot) ($path)." }
                }
                try { $instance.Process.Kill() } catch { Write-Warn "nie udało się ubić slotu $($instance.Slot): $($_.Exception.Message)" }
            }
            foreach ($instance in $Instances) { [void]$instance.Process.WaitForExit(15000) }
            break
        }
        if (($now - $lastProgress).TotalSeconds -ge 20) {
            $lastProgress = $now
            $tail = @(Get-AutoMarkerEvent -Line (Read-AutoTailLine -Path $Ctx.Layout.StdoutPath))
            $lastEvent = '-'
            if ($tail.Count -gt 0) { $lastEvent = ($tail[$tail.Count - 1].Raw -replace '^.*MF3AUTO ', '') }
            Write-Info ("  [{0,4:N0} s] działa: {1}; ostatnie zdarzenie: {2}" -f $elapsed, $alive.Count, $lastEvent)
        }
        Start-Sleep -Seconds $PollSeconds
    }
    $codes = @{}
    foreach ($instance in $Instances) {
        if ($instance.Process.HasExited) { $codes["$($instance.Slot)"] = $instance.Process.ExitCode }
    }
    return @{
        Reason = $reason
        ElapsedSec = [int]((Get-Date) - $started).TotalSeconds
        ExitCodes = $codes
        Dumps = $dumps
    }
}

# ----------------------------------------------------------------------------------------------
# Jeden scenariusz
# ----------------------------------------------------------------------------------------------

function Copy-AutoLogTo {
    param($Ctx, [string]$Dir)
    New-Item -ItemType Directory -Force -Path $Dir | Out-Null
    $copied = @()
    $sources = @(Get-LogFile -Ctx $Ctx)
    if (Test-Path -LiteralPath $Ctx.Layout.StdoutPath -PathType Leaf) { $sources += @(Get-Item -LiteralPath $Ctx.Layout.StdoutPath) }
    foreach ($file in $sources) {
        try {
            Copy-SharedFile -Ctx $Ctx -Source $file.FullName -Destination (Join-Path $Dir $file.Name)
            $copied += $file.Name
        } catch {
            Write-Warn "nie udało się skopiować $($file.FullName): $($_.Exception.Message)"
        }
    }
    foreach ($cfg in @(Get-ChildItem -LiteralPath $Ctx.Layout.DevDir -File -Filter 'auto_slot*.txt' -ErrorAction SilentlyContinue)) {
        Copy-Item -LiteralPath $cfg.FullName -Destination (Join-Path $Dir $cfg.Name) -Force
    }
    return $copied
}

function Invoke-AutoScenario {
    param($Scenario, $Ctx, [hashtable]$Opt, [string]$RunDir, [string]$Template)
    $id = [string]$Scenario.id
    $instanceCount = @($Scenario.slots).Count
    $runId = "$id-" + (Get-Date).ToString('HHmmss')
    $dir = Join-Path $RunDir $id
    Write-Info ''
    Write-Info "=== ${id}: $($Scenario.title) ($instanceCount instancje) ==="
    foreach ($need in @(Get-AutoProp -Object $Scenario -Name 'needs' -Default @())) { Write-Info "  wymaga: $need" }

    $staging = Join-Path $RunDir "_staging_$id"
    New-Item -ItemType Directory -Force -Path $staging | Out-Null
    $modDir = New-AutoStagingMod -Root $staging -Template $Template -Scenario $Scenario -RunId $runId -Save $Opt.Save -TimeoutScale $Opt.TimeoutScale
    $mods = @($modDir)
    foreach ($extra in @(Get-AutoProp -Object $Scenario -Name 'mods' -Default @())) {
        $path = Join-Path (Get-AutoRoot) ([string]$extra)
        if (-not (Test-Path -LiteralPath (Join-Path $path 'mod.json') -PathType Leaf)) { throw "Scenariusz '$id': brak moda '$extra' ($path)." }
        $mods += $path
    }

    # instalacja modów (DLL zostały zainstalowane wcześniej, raz na całe wywołanie)
    $installCtx = Resolve-Option -Raw @{ Command = 'install'; GameDir = $Ctx.GameDir; UserDataDir = $Ctx.UserDataDir; Mod = $mods; DryRun = $Ctx.DryRun }
    Invoke-InstallCommand -Ctx $installCtx | Out-Null

    # config per instancja (MF3_CONFIG), osobny plik na slot
    $savePath = Find-AutoSaveFile -UserDataDir $Ctx.UserDataDir -Name ([string]$Opt.Save)
    $configPaths = @()
    for ($n = 1; $n -le $instanceCount; $n++) {
        $entries = @(Get-AutoProp -Object @($Scenario.slots)[$n - 1] -Name 'config' -Default @())
        $entries = @(Resolve-AutoConfigEntry -Entry @($entries | ForEach-Object { [string]$_ }) -SavePath $savePath)
        if ($Ctx.DryRun) { Write-Info "[DRY-RUN] config slotu ${n}: $($entries -join ' ')" }
        $text = ConvertTo-ConfigText -Entry $entries
        $path = Join-Path $Ctx.Layout.DevDir "auto_slot$n.txt"
        Write-Mf3Text -Ctx $Ctx -Path $path -Text $text
        $configPaths += $path
    }

    $timeout = [int]([double](Get-AutoProp -Object $Scenario -Name 'timeoutSec' -Default 900) * $Opt.TimeoutScale)
    $stall = [int]([double](Get-AutoProp -Object $Scenario -Name 'stallSec' -Default 150) * $Opt.TimeoutScale)
    $manual = @(Get-AutoProp -Object $Scenario -Name 'manual' -Default @())

    if ($Ctx.DryRun) {
        Write-Info "[DRY-RUN] clean-logs, start $instanceCount instancji, limit $timeout s, zastój $stall s"
        for ($n = 1; $n -le $instanceCount; $n++) {
            $dryUri = (Get-AutoModId) + "::/mf3_auto_s$n.lua"
            Write-Info "[DRY-RUN] slot ${n}: TransportFever3.exe --script `"$dryUri`" (MF3_CONFIG=$($configPaths[$n - 1]))"
        }
        return [pscustomobject]@{ Id = $id; Title = [string]$Scenario.title; Verdict = 'DRYRUN'; Result = @(); Dir = $dir }
    }

    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    Invoke-CleanLogsCommand -Ctx $Ctx | Out-Null
    $startTime = Get-Date
    $instances = @()
    for ($n = 1; $n -le $instanceCount; $n++) {
        if ($n -gt 1 -and $Opt.DelaySeconds -gt 0) { Start-Sleep -Seconds $Opt.DelaySeconds }
        $uri = (Get-AutoModId) + "::/mf3_auto_s$n.lua"
        $proc = Start-AutoInstance -ExePath $Ctx.Layout.ExePath -WorkDir $Ctx.GameDir -ConfigPath $configPaths[$n - 1] -ScriptUri $uri
        $instances += [pscustomobject]@{ Slot = $n; Process = $proc }
        Write-Info "  slot ${n}: PID $($proc.Id), --script $uri"
    }
    $pids = @{}
    foreach ($instance in $instances) { $pids["$($instance.Slot)"] = $instance.Process.Id }

    $wait = Wait-AutoRun -Instances $instances -Ctx $Ctx -TimeoutSec $timeout -StallSec $stall -DumpDir $dir `
        -MakeDump (-not $Opt.NoDump) -FullDump $Opt.FullDump
    Write-Info "  koniec: $($wait.Reason) po $($wait.ElapsedSec) s"

    # po zamknięciu gry: logi do folderu wyników i ocena
    $copied = Copy-AutoLogTo -Ctx $Ctx -Dir (Join-Path $dir 'logs')
    $logs = Read-AutoLogSet -Ctx $Ctx
    $events = @(Get-AutoDriverEvent -Logs $logs)
    $driverText = @($events | ForEach-Object { $_.Raw })
    Write-Mf3Text -Ctx $Ctx -Path (Join-Path $dir 'driver.txt') -Text (($driverText -join "`r`n") + "`r`n")
    $discover = @($events | Where-Object { $_.Ev -like 'DISCOVER*' } | ForEach-Object { $_.Raw })
    if ($discover.Count -gt 0) {
        Write-Mf3Text -Ctx $Ctx -Path (Join-Path $dir 'discover.txt') -Text (($discover -join "`r`n") + "`r`n")
    }
    $crash = @(Get-AutoNewCrashFile -Ctx $Ctx -Since $startTime)

    $result = @()
    $result += @(Get-AutoImplicitResult -Events $events -Wait $wait -Instances $instanceCount -NewCrashFile $crash)
    foreach ($check in @(Get-AutoProp -Object $Scenario -Name 'checks' -Default @())) {
        $result += Test-AutoCheck -Check $check -Logs $logs -Pids $pids -Events $events -ExitCodes $wait.ExitCodes -Instances $instanceCount `
            -Dirs @{ UserData = $Ctx.UserDataDir; Mf3 = $Ctx.Layout.Mf3Dir } -Since $startTime
    }
    $verdict = Get-AutoVerdict -Result $result
    $report = Format-AutoReport -Scenario $Scenario -Result $result -Wait $wait -Verdict $verdict -Save $Opt.Save `
        -Manual $manual -Started $startTime.ToString('s')
    Write-Mf3Text -Ctx $Ctx -Path (Join-Path $dir 'report.md') -Text $report
    $json = [ordered]@{
        id = $id
        verdict = $verdict
        reason = $wait.Reason
        elapsedSec = $wait.ElapsedSec
        exitCodes = $wait.ExitCodes
        dumps = @($wait.Dumps)
        logs = $copied
        checks = @($result | ForEach-Object { [ordered]@{ id = $_.Id; status = $_.Status; count = $_.Count; evidence = $_.Evidence } })
    }
    Write-Mf3Text -Ctx $Ctx -Path (Join-Path $dir 'result.json') -Text (($json | ConvertTo-Json -Depth 6) + "`r`n")

    foreach ($item in $result) {
        if ($item.Status -in 'FAIL', 'WARN') { Write-Info ("  {0,-4} {1}: {2}" -f $item.Status, $item.Id, $item.Title) }
    }
    Write-Info "  werdykt $id : $verdict  (raport: $(Join-Path $dir 'report.md'))"
    return [pscustomobject]@{ Id = $id; Title = [string]$Scenario.title; Verdict = $verdict; Result = $result; Dir = $dir }
}

# ----------------------------------------------------------------------------------------------
# run
# ----------------------------------------------------------------------------------------------

function Invoke-AutoRunCommand {
    param([hashtable]$Opt)
    $ctx = Resolve-Option -Raw @{
        Command = 'run'; GameDir = $Opt.GameDir; UserDataDir = $Opt.UserDataDir; Repo = $Opt.Repo
        Pr = $Opt.Pr; Run = $Opt.CiRun; From = $Opt.From; DryRun = $Opt.DryRun
    }
    Assert-GameDir -Ctx $ctx
    Assert-GameNotRunning -Ctx $ctx
    $all = @(Get-AutoScenarioList)
    $selected = @(Select-AutoScenario -All $all -Name $Opt.Scenario)
    $template = [System.IO.File]::ReadAllText((Join-Path (Get-AutoDir) 'driver/mf3_auto_driver.lua'), [System.Text.Encoding]::UTF8)

    $base = Join-Path $ctx.Layout.DevDir 'auto'
    if ($Opt.OutDir) { $base = Resolve-FullPath -Path $Opt.OutDir }
    if ($ctx.DryRun) { $base = Join-Path ([System.IO.Path]::GetTempPath()) 'mf3_auto_dryrun' }
    $runDir = Join-Path $base (Get-Date).ToString('yyyyMMdd-HHmmss')
    Write-Info "Wyniki: $runDir"
    New-Item -ItemType Directory -Force -Path $runDir | Out-Null
    if (-not $Opt.Save) {
        Write-Warn 'bez -Save sterownik wczyta OSTATNIO UŻYTY zapis profilu (zalecane: -Save "<nazwa kopii testowej>").'
    }

    $installedHere = ($Opt.Pr -gt 0) -or ($Opt.CiRun -gt 0) -or [bool]$Opt.From
    if ($installedHere) {
        Invoke-InstallCommand -Ctx $ctx | Out-Null
    }
    $outcomes = @()
    try {
        foreach ($scenario in $selected) {
            $returned = @(Invoke-AutoScenario -Scenario $scenario -Ctx $ctx -Opt $Opt -RunDir $runDir -Template $template)
            $outcomes += @($returned | Where-Object { $null -ne $_ -and $null -ne $_.PSObject.Properties['Verdict'] })
        }
    } finally {
        $doRestore = $installedHere -and -not $Opt.NoRestore
        if ($Opt.Restore) { $doRestore = $true }
        if ($doRestore -and -not $ctx.DryRun) {
            Write-Info ''
            Write-Info 'Przywracanie oryginałów (mf3_dev restore)...'
            try {
                $restoreCtx = Resolve-Option -Raw @{ Command = 'restore'; GameDir = $ctx.GameDir; UserDataDir = $ctx.UserDataDir }
                Invoke-RestoreCommand -Ctx $restoreCtx
            } catch {
                Write-Warn "restore nie powiódł się: $($_.Exception.Message). Uruchom: tools\mf3_dev.ps1 restore"
            }
        }
        if (-not $ctx.DryRun) {
            $summary = @('# Podsumowanie testów w grze', '', '| Scenariusz | Werdykt | Opis |', '| :--- | :--- | :--- |')
            foreach ($item in $outcomes) { $summary += "| $($item.Id) | $($item.Verdict) | $(ConvertTo-AutoTableCell -Text $item.Title) |" }
            Write-Mf3Text -Ctx $ctx -Path (Join-Path $runDir 'summary.md') -Text (($summary -join "`r`n") + "`r`n")
            # katalogi pomocnicze z modami nie są wynikiem
            foreach ($staging in @(Get-ChildItem -LiteralPath $runDir -Directory -Filter '_staging_*' -ErrorAction SilentlyContinue)) {
                Remove-Item -LiteralPath $staging.FullName -Recurse -Force -ErrorAction SilentlyContinue
            }
        }
    }
    Write-Info ''
    Write-Info '=== Podsumowanie ==='
    foreach ($item in $outcomes) { Write-Info ('{0,-12} {1}  {2}' -f $item.Id, $item.Verdict, $item.Title) }
    $failed = @($outcomes | Where-Object { $_.Verdict -eq 'FAIL' })
    return $failed.Count
}

function Invoke-Mf3Auto {
    param([hashtable]$Opt)
    $ErrorActionPreference = 'Stop'
    Set-StrictMode -Version 2.0
    switch ($Opt.Command) {
        'list' { Invoke-AutoListCommand; return 0 }
        'run' { return (Invoke-AutoRunCommand -Opt $Opt) }
        default { Show-AutoUsage; return 0 }
    }
}

# Wczytanie skryptu kropką (testy Pester) tylko definiuje funkcje.
if ($MyInvocation.InvocationName -ne '.') {
    try {
        $exitCode = Invoke-Mf3Auto -Opt $script:AutoOption
        exit ([int]@($exitCode)[-1])
    } catch {
        Write-Host "BŁĄD: $($_.Exception.Message)" -ForegroundColor Red
        exit 2
    }
}
