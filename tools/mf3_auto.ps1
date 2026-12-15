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

    -Save2 <nazwa>: drugi zapis dla scenariuszy lobby (znacznik {SAVE2} w polu 'env' slotu, np. zmiana
    zapisu w otwartym lobby, M_lobby_save, D-131); bez niego takie scenariusze są pomijane (SKIP).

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
    [string]$BaseSave,
    [string]$Save2,
    [string]$OutDir,
    [double]$TimeoutScale = 1.0,
    [int]$DelaySeconds = 5,
    [switch]$FullDump,
    [switch]$NoDump,
    [switch]$Restore,
    [switch]$NoRestore,
    [switch]$DryRun,
    [switch]$Comment,
    [int]$CommentPr,
    [switch]$Quick,
    [int]$BudgetMin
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
    BaseSave = $BaseSave
    Save2 = $Save2
    OutDir = $OutDir
    TimeoutScale = $TimeoutScale
    DelaySeconds = $DelaySeconds
    FullDump = [bool]$FullDump
    NoDump = [bool]$NoDump
    Restore = [bool]$Restore
    NoRestore = [bool]$NoRestore
    DryRun = [bool]$DryRun
    Comment = [bool]$Comment
    CommentPr = $CommentPr
    Quick = [bool]$Quick
    BudgetMin = $BudgetMin
}

. (Join-Path $PSScriptRoot 'mf3_dev.ps1')

# Ścieżki i stałe jako funkcje: $PSScriptRoot w funkcji wskazuje katalog tego skryptu także po wczytaniu
# kropką (testy), a zmienne $script: zależałyby od zakresu wczytania.
function Get-AutoRoot { return (Split-Path -Parent $PSScriptRoot) }
function Get-AutoDir { return (Join-Path $PSScriptRoot 'auto') }
function Get-AutoModId { return 'mf3_auto_1' }
function Get-AutoOpName {
    return @('mark', 'wait_event', 'wait_sec', 'wait_updates', 'wait_game_updates', 'load_save', 'reload_save',
        'set_speed', 'ensure_running', 'wait_speed', 'call', 'native', 'ipc', 'save_game', 'snapshot', 'discover', 'build', 'job',
        'probe_saves', 'load_wait_start', 'wait_ipc', 'quit')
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

# Dwie instancje na jednym PC dzielą folder zapisów: bez znacznika oba autozapisy piszą te same
# pliki mf3_autosave_1/2 i gra zawodzi przy zapisie (wynik 2026-12-05, D-93). Gdy slot ma
# autosave=1 i nie ma autosave_tag, dopisuje autosave_tag=slotN (tylko przy 2 lub więcej slotach).
function Add-AutoAutosaveTag {
    param([string[]]$Entry, [int]$SlotNumber, [int]$SlotCount)
    $entries = @($Entry | ForEach-Object { [string]$_ })
    if ($SlotCount -lt 2) { return $entries }
    $hasAutosave = @($entries | Where-Object { $_ -match '^\s*autosave\s*=\s*1\s*$' }).Count -gt 0
    $hasTag = @($entries | Where-Object { $_ -match '^\s*autosave_tag\s*=' }).Count -gt 0
    if ($hasAutosave -and -not $hasTag) { $entries += "autosave_tag=slot$SlotNumber" }
    return $entries
}

# Pliki gracza w folderze zapisów, które test mógłby skasować: autozapis gry co minutę przy limicie
# 10 plików usuwa rotacją starsze autozapisy gracza (wynik 2026-12-05). Pole 'protectSaves' scenariusza
# (wzorce nazw w <UserDataDir>\save, także w podfolderach): kopia do $BackupDir przed startem.
function Protect-AutoPlayerSave {
    param([string]$UserDataDir, [string[]]$Glob, [string]$BackupDir)
    $root = Join-Path $UserDataDir 'save'
    $kept = @()
    if (-not (Test-Path -LiteralPath $root -PathType Container)) { return $kept }
    $rootFull = (Resolve-Path -LiteralPath $root).Path.TrimEnd('\', '/')
    foreach ($pattern in @($Glob)) {
        foreach ($file in @(Get-ChildItem -LiteralPath $root -Filter $pattern -File -Recurse -ErrorAction SilentlyContinue)) {
            $relative = $file.FullName.Substring($rootFull.Length).TrimStart('\', '/')
            if (@($kept | Where-Object { $_.Relative -eq $relative }).Count -gt 0) { continue }
            $backup = Join-Path $BackupDir $relative
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $backup) | Out-Null
            Copy-Item -LiteralPath $file.FullName -Destination $backup -Force
            $kept += [pscustomobject]@{ Relative = $relative; Original = $file.FullName; Backup = $backup }
        }
    }
    return $kept
}

# Po teście: przywraca pliki gracza, których nie ma (skasowane rotacją albo błędem); istniejących nie rusza.
function Restore-AutoPlayerSave {
    param($Kept)
    $restored = 0
    foreach ($item in @($Kept)) {
        if (Test-Path -LiteralPath $item.Original -PathType Leaf) { continue }
        if (-not (Test-Path -LiteralPath $item.Backup -PathType Leaf)) { continue }
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $item.Original) | Out-Null
        Copy-Item -LiteralPath $item.Backup -Destination $item.Original -Force
        $restored++
    }
    return $restored
}

function Show-AutoUsage {
    Write-Host @'
mf3_auto.ps1 <polecenie> [opcje]

  list                              Lista scenariuszy (id, grupa, liczba instancji, opis).
  run <id|grupa|all> ...            Uruchamia scenariusze: gra startuje sama, sterownik wczytuje zapis i
                                    wykonuje kroki, skrypt zbiera logi i wypisuje PASS/FAIL.
        -Save <nazwa zapisu>        Zapis do wczytania (bez tego: ostatnio użyty zapis profilu).
        -BaseSave <nazwa zapisu>    Zapis bez modów MF3 dla scenariuszy z "save": "base" (pomiar bez MF3,
                                    grupa V1); bez tego taki scenariusz bierze -Save.
        -Pr <nr> | -CiRun <id> | -From <folder|zip>
                                    Najpierw zainstaluj DLL (jak mf3_dev install); po testach restore.
        -OutDir <folder>            Gdzie zapisać wyniki (domyślnie mf3\dev\auto\<data>).
        -TimeoutScale <liczba>      Mnożnik limitów czasu scenariuszy (np. 2 na wolnym PC).
        -NoDump | -FullDump         Bez zrzutu pamięci przy zawieszeniu | pełny zrzut (duży plik).
        -Restore | -NoRestore       Wymuś albo pomiń restore na końcu.
        -DryRun                     Tylko pokaż plan (nic nie uruchamia).
        -Quick                      Profil szybki: scenariusze z blokiem "quick" (krótsze fazy, kroki wait_ipc);
                                    "run quick" bierze zestaw szybki (scenariusze z quick.suite) i włącza -Quick.
        -BudgetMin <minuty>         Przerywa przed startem gry, gdy szacunek czasu planu przekracza budżet.
        -Comment [-CommentPr <nr>]  Po testach dodaj komentarz z wynikiem do PR (-CommentPr albo -Pr).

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
        foreach ($click in @(Get-AutoProp -Object $slot -Name 'clicks' -Default @())) {
            foreach ($rx in 'after', 'until') {
                $text = [string](Get-AutoProp -Object $click -Name $rx -Default '')
                if ($text) {
                    try { [void][regex]::new($text) } catch { throw "Scenariusz '$id', slot ${number}: zły regex w clicks.${rx}: '$text'." }
                }
            }
            foreach ($coord in 'x', 'y') {
                $value = [double](Get-AutoProp -Object $click -Name $coord -Default 0.5)
                if ($value -le 0 -or $value -ge 1) { throw "Scenariusz '$id', slot ${number}: clicks.${coord} musi być ułamkiem z przedziału (0, 1)." }
            }
            if ([int](Get-AutoProp -Object $click -Name 'max' -Default 8) -lt 1) { throw "Scenariusz '$id', slot ${number}: clicks.max musi być co najmniej 1." }
        }
        $slotEnv = Get-AutoProp -Object $slot -Name 'env' -Default $null
        if ($null -ne $slotEnv) {
            foreach ($prop in $slotEnv.PSObject.Properties) {
                if ($prop.Name -notmatch '^MF3_[A-Z0-9_]+$') { throw "Scenariusz '$id', slot ${number}: zła nazwa zmiennej środowiska '$($prop.Name)' (MF3_ i wielkie litery)." }
                if ([string]$prop.Value -notmatch '^[^\r\n]*$') { throw "Scenariusz '$id', slot ${number}: wartość zmiennej '$($prop.Name)' nie może mieć nowej linii." }
            }
        }
    }
    foreach ($spec in @(Get-AutoModSpec -Scenario $Scenario)) {
        if (-not $spec.Path) { throw "Scenariusz '$id': wpis 'mods' bez ścieżki." }
    }
    # quick profile (D-171): a block on the scenario and objects on steps and checks
    $quickBlock = Get-AutoProp -Object $Scenario -Name 'quick' -Default $null
    if ($null -ne $quickBlock) {
        foreach ($name in 'timeoutSec', 'stallSec') {
            $value = Get-AutoProp -Object $quickBlock -Name $name -Default $null
            if ($null -ne $value -and [double]$value -le 0) { throw "Scenariusz '$id': quick.$name musi być dodatnie." }
        }
    }
    $slotNumber = 0
    foreach ($slot in $slots) {
        $slotNumber++
        foreach ($step in @(Get-AutoProp -Object $slot -Name 'steps' -Default @())) {
            $override = Get-AutoProp -Object $step -Name 'quick' -Default $null
            if ($null -eq $override) { continue }
            if ($null -eq $quickBlock) { throw "Scenariusz '$id', slot ${slotNumber}: krok z 'quick' bez bloku 'quick' scenariusza." }
            $overrideOp = [string](Get-AutoProp -Object $override -Name 'op' -Default '')
            if ($overrideOp -and (Get-AutoOpName) -notcontains $overrideOp) { throw "Scenariusz '$id', slot ${slotNumber}: quick.op '$overrideOp' nie jest znanym op." }
        }
    }
    foreach ($check in @(Get-AutoProp -Object $Scenario -Name 'checks' -Default @())) {
        if ($null -ne (Get-AutoProp -Object $check -Name 'quick' -Default $null) -and $null -eq $quickBlock) {
            throw "Scenariusz '$id', check '$(Get-AutoProp -Object $check -Name 'id' -Default '')': 'quick' bez bloku 'quick' scenariusza."
        }
    }
    # measurement scenarios of the v1 criterion (D-159)
    $native = [string](Get-AutoProp -Object $Scenario -Name 'native' -Default 'on')
    if ($native -notin 'on', 'off') { throw "Scenariusz '$id': 'native' musi być 'on' albo 'off'." }
    $saveKind = [string](Get-AutoProp -Object $Scenario -Name 'save' -Default 'main')
    if ($saveKind -notin 'main', 'base') { throw "Scenariusz '$id': 'save' musi być 'main' albo 'base'." }
    $metrics = [string](Get-AutoProp -Object $Scenario -Name 'metrics' -Default '')
    if ($metrics -notin '', 'baseline', 'session') { throw "Scenariusz '$id': 'metrics' musi być 'baseline' albo 'session'." }
    foreach ($glob in @(Get-AutoProp -Object $Scenario -Name 'protectSaves' -Default @())) {
        if ([string]$glob -notmatch '^[A-Za-z0-9_*?.-]+$' -or [string]$glob -match '\.\.') {
            throw "Scenariusz '$id': zły wzorzec w 'protectSaves': '$glob' (litery, cyfry, _ - . * ?, bez '..')."
        }
    }
    $seen = @{}
    foreach ($check in @(Get-AutoProp -Object $Scenario -Name 'checks' -Default @())) {
        $checkId = Get-AutoProp -Object $check -Name 'id' -Default ''
        if (-not $checkId) { throw "Scenariusz '$id': check bez 'id'." }
        if ($seen.ContainsKey($checkId)) { throw "Scenariusz '$id': powtórzony check '$checkId'." }
        $seen[$checkId] = $true
        $type = Get-AutoProp -Object $check -Name 'type' -Default 'log'
        if ($type -notin 'log', 'driver', 'exit', 'abort', 'file', 'common', 'pair') { throw "Scenariusz '$id', check '$checkId': nieznany typ '$type'." }
        $pattern = Get-AutoProp -Object $check -Name 'pattern' -Default $null
        if ($type -in 'log', 'common', 'pair' -and -not $pattern) { throw "Scenariusz '$id', check '$checkId': brak 'pattern'." }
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
        } elseif ($wanted -eq 'quick') {
            # the quick suite: scenarios whose quick profile says "suite": true (D-171)
            $found = @($All | Where-Object { [bool](Get-AutoProp -Object (Get-AutoProp -Object $_ -Name 'quick' -Default $null) -Name 'suite' -Default $false) })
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

# ----------------------------------------------------------------------------------------------
# Profil szybki i szacunek czasu (D-171)
# ----------------------------------------------------------------------------------------------

# A scenario may carry a "quick" block: { "suite": true, "timeoutSec": N, "stallSec": N } at the scenario level
# and a "quick" object on a step or a check. In the quick profile the step's properties are overwritten by
# that object (for example a shorter "sec", or another "op" such as wait_ipc), and { "skip": true } drops the
# step or the check. A scenario without the block has no quick profile and runs as written.
function Merge-AutoQuickProp {
    param($Target, $Override)
    foreach ($prop in @($Override.PSObject.Properties)) {
        if ($prop.Name -eq 'skip') { continue }
        if ($null -ne $Target.PSObject.Properties[$prop.Name]) {
            $Target.PSObject.Properties[$prop.Name].Value = $prop.Value
        } else {
            Add-Member -InputObject $Target -MemberType NoteProperty -Name $prop.Name -Value $prop.Value
        }
    }
}

function Test-AutoQuickProfile {
    param($Scenario)
    return ($null -ne (Get-AutoProp -Object $Scenario -Name 'quick' -Default $null))
}

# A copy of the scenario with the quick profile applied; a scenario without a profile is returned as it is.
function Get-AutoQuickScenario {
    param($Scenario)
    $quickBlock = Get-AutoProp -Object $Scenario -Name 'quick' -Default $null
    if ($null -eq $quickBlock) { return $Scenario }
    $copy = $Scenario | ConvertTo-Json -Depth 30 | ConvertFrom-Json
    foreach ($slot in @($copy.slots)) {
        $kept = @()
        foreach ($step in @($slot.steps)) {
            $override = Get-AutoProp -Object $step -Name 'quick' -Default $null
            if ($null -ne $override) {
                if ([bool](Get-AutoProp -Object $override -Name 'skip' -Default $false)) { continue }
                Merge-AutoQuickProp -Target $step -Override $override
                [void]$step.PSObject.Properties.Remove('quick')
            }
            $kept += $step
        }
        $slot.steps = $kept
    }
    $keptChecks = @()
    foreach ($check in @(Get-AutoProp -Object $copy -Name 'checks' -Default @())) {
        $override = Get-AutoProp -Object $check -Name 'quick' -Default $null
        if ($null -ne $override) {
            if ([bool](Get-AutoProp -Object $override -Name 'skip' -Default $false)) { continue }
            Merge-AutoQuickProp -Target $check -Override $override
            [void]$check.PSObject.Properties.Remove('quick')
        }
        $keptChecks += $check
    }
    if ($null -ne $copy.PSObject.Properties['checks']) { $copy.checks = $keptChecks }
    $scenarioOverride = [pscustomobject]@{}
    foreach ($name in 'timeoutSec', 'stallSec') {
        $value = Get-AutoProp -Object $quickBlock -Name $name -Default $null
        if ($null -ne $value) { Add-Member -InputObject $scenarioOverride -MemberType NoteProperty -Name $name -Value $value }
    }
    Merge-AutoQuickProp -Target $copy -Override $scenarioOverride
    $copy.title = "[quick] $([string]$copy.title)"
    return $copy
}

# Rough duration of a scenario in seconds: the longest slot, from the scripted waits plus fixed allowances for
# the menu, every world load and every job. A step may say how long it takes in "est" (seconds). It is a plan
# figure for -BudgetMin and for the list, not a measurement: waits that end early (wait_ipc) count at most 60 s
# unless "est" says otherwise, and the load time of a big save is "estLoadSec" of the scenario.
function Get-AutoEstimateSec {
    param($Scenario)
    $loadSec = [double](Get-AutoProp -Object $Scenario -Name 'estLoadSec' -Default 60)
    $longest = 0.0
    foreach ($slot in @($Scenario.slots)) {
        $sum = 0.0
        foreach ($step in @($slot.steps)) {
            $est = Get-AutoProp -Object $step -Name 'est' -Default $null
            if ($null -ne $est) { $sum += [double]$est; continue }
            switch ([string](Get-AutoProp -Object $step -Name 'op' -Default '')) {
                'wait_event' { $sum += 45 }
                { $_ -in 'load_save', 'reload_save', 'load_wait_start' } { $sum += $loadSec }
                'wait_sec' { $sum += [double](Get-AutoProp -Object $step -Name 'sec' -Default 0) }
                'set_speed' {
                    $times = [double](Get-AutoProp -Object $step -Name 'times' -Default 1)
                    $sum += [math]::Max(0, $times - 1) * [double](Get-AutoProp -Object $step -Name 'interval_sec' -Default 0)
                }
                'wait_speed' { $sum += [double](Get-AutoProp -Object $step -Name 'hold_sec' -Default 0) }
                'wait_ipc' { $sum += [math]::Min(60, [double](Get-AutoProp -Object $step -Name 'timeout' -Default 120)) }
                'job' { $sum += 20 }
                'ensure_running' { $sum += 5 }
                'save_game' { $sum += 15 }
                default { }
            }
        }
        if ($sum -gt $longest) { $longest = $sum }
    }
    return [int][math]::Ceiling($longest + 30)
}

function Format-AutoMinute {
    param([double]$Seconds)
    return ('~{0} min' -f [int][math]::Ceiling($Seconds / 60))
}

function Invoke-AutoListCommand {
    $all = @(Get-AutoScenarioList)
    foreach ($item in $all) {
        $group = Get-AutoProp -Object $item -Name 'group' -Default '-'
        $count = @($item.slots).Count
        $timeText = Format-AutoMinute -Seconds (Get-AutoEstimateSec -Scenario $item)
        if (Test-AutoQuickProfile -Scenario $item) {
            $timeText += ', quick ' + (Format-AutoMinute -Seconds (Get-AutoEstimateSec -Scenario (Get-AutoQuickScenario -Scenario $item)))
        }
        Write-Info ('{0,-12} grupa {1,-2} instancje {2}  {3}  [{4}]' -f $item.id, $group, $count, $item.title, $timeText)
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
        if ($copy['op'] -in 'load_save', 'reload_save', 'probe_saves', 'load_wait_start' -and $Save -and -not $copy.Contains('name')) { $copy['name'] = $Save }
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

# Mody dodatkowe scenariusza ('mods'): ścieżka (względem korzenia repo) albo obiekt
# { "path": "mod/mf3_bridge", "include": [ { "from": "mod/mf3_codec", "to": "content/mf3_codec" } ] }.
# 'include' kopiuje dodatkowy folder do moda (mf3_bridge wymaga mf3_codec w content/).
function Get-AutoModSpec {
    param($Scenario)
    $specs = @()
    foreach ($entry in @(Get-AutoProp -Object $Scenario -Name 'mods' -Default @())) {
        if ($entry -is [string]) {
            $specs += [pscustomobject]@{ Path = [string]$entry; Include = @() }
        } else {
            $include = @()
            foreach ($item in @(Get-AutoProp -Object $entry -Name 'include' -Default @())) {
                $include += [pscustomobject]@{ From = [string](Get-AutoProp -Object $item -Name 'from' -Default ''); To = [string](Get-AutoProp -Object $item -Name 'to' -Default '') }
            }
            $specs += [pscustomobject]@{ Path = [string](Get-AutoProp -Object $entry -Name 'path' -Default ''); Include = $include }
        }
    }
    return $specs
}

# Lista brakujących elementów (puste = wszystko jest).
function Get-AutoMissingMod {
    param($Spec)
    $missing = @()
    foreach ($item in @($Spec)) {
        $modPath = Join-Path (Get-AutoRoot) $item.Path
        if (-not (Test-Path -LiteralPath (Join-Path $modPath 'mod.json') -PathType Leaf)) { $missing += $item.Path }
        foreach ($include in @($item.Include)) {
            if (-not (Test-Path -LiteralPath (Join-Path (Get-AutoRoot) $include.From) -PathType Container)) { $missing += $include.From }
        }
    }
    return $missing
}

# Zwraca folder do zainstalowania (dla 'include' kopia w katalogu roboczym, nazwa folderu = nazwa moda).
function New-AutoExtraMod {
    param($Spec, [string]$Root)
    $source = Join-Path (Get-AutoRoot) $Spec.Path
    if (@($Spec.Include).Count -eq 0) { return $source }
    # A mod with its own manifest (mf3_include.json) gets its folders from the installer, which resolves
    # them next to the mod in the repository tree. A copy in the staging folder would break that
    # ("../mf3_codec" missing next to it), so such a mod is installed from the repository as it is.
    if (Test-Path -LiteralPath (Join-Path $source 'mf3_include.json') -PathType Leaf) { return $source }
    $target = Join-Path $Root (Split-Path -Leaf $source)
    if (Test-Path -LiteralPath $target) { Remove-Item -LiteralPath $target -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $Root | Out-Null
    Copy-Item -LiteralPath $source -Destination $target -Recurse
    foreach ($include in @($Spec.Include)) {
        $destination = Join-Path $target $include.To
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $destination) | Out-Null
        Copy-Item -LiteralPath (Join-Path (Get-AutoRoot) $include.From) -Destination $destination -Recurse
    }
    return $target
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

# Dwie instancje piszą do jednego stdout.txt, więc linie przeplatają się w środku ("...spaMF3AUTO run=...",
# "t=MF3AUTO run=... slot=1 ..."). Dlatego każdy wiersz jest dzielony na segmenty od KAŻDEGO wystąpienia
# "MF3AUTO " do następnego; segment bez pełnego "run= slot= t= ev=" jest odrzucany, a segment urwany przez
# następny znacznik dostaje Truncated = $true (jego Rest może być niepełny).
function Get-AutoMarkerEvent {
    param([string[]]$Line)
    $events = New-Object System.Collections.Generic.List[object]
    foreach ($text in @($Line)) {
        if ($null -eq $text) { continue }
        $starts = New-Object System.Collections.Generic.List[int]
        $from = 0
        while ($true) {
            $at = $text.IndexOf('MF3AUTO', $from, [System.StringComparison]::Ordinal)
            if ($at -lt 0) { break }
            $starts.Add($at)
            $from = $at + 7
        }
        for ($i = 0; $i -lt $starts.Count; $i++) {
            $begin = $starts[$i] + 7
            $cut = $false
            $end = $text.Length
            if ($i + 1 -lt $starts.Count) { $end = $starts[$i + 1]; $cut = $true }
            if ($begin -ge $end -or $text[$begin] -ne ' ') { continue }
            $body = $text.Substring($begin + 1, $end - $begin - 1)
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
            $events.Add([pscustomobject]@{ Run = $runId; Slot = $slotNumber; T = $seconds; Ev = $name; Rest = $rest
                Fields = $fields; Raw = ('MF3AUTO ' + $body.TrimEnd()); Truncated = $cut })
        }
    }
    return $events.ToArray()
}

# Scala zdarzenia z kilku odczytów stdout.txt (także tych zebranych w trakcie gry): bez duplikatów, kompletny
# segment wygrywa z urwanym, wynik posortowany po czasie sterownika.
function Merge-AutoMarkerEvent {
    param([Alias('Event')][object[]]$MarkerEvent)
    $complete = @{}
    $order = New-Object System.Collections.Generic.List[object]
    foreach ($e in @($MarkerEvent)) {
        if ($null -eq $e -or $e.Truncated) { continue }
        $key = "$($e.Run)|$($e.Slot)|$($e.T)|$($e.Ev)|$($e.Rest)"
        if (-not $complete.ContainsKey($key)) { $complete[$key] = $e; $order.Add($e) }
    }
    $partial = @{}
    foreach ($e in @($MarkerEvent)) {
        if ($null -eq $e -or -not $e.Truncated) { continue }
        $prefix = "$($e.Run)|$($e.Slot)|$($e.T)|$($e.Ev)|"
        $covered = $false
        foreach ($c in $order) {
            if ("$($c.Run)|$($c.Slot)|$($c.T)|$($c.Ev)|" -eq $prefix -and $c.Rest.StartsWith($e.Rest, [System.StringComparison]::Ordinal)) {
                $covered = $true
                break
            }
        }
        if ($covered) { continue }
        $key = $prefix + $e.Rest
        if (-not $partial.ContainsKey($key)) { $partial[$key] = $e; $order.Add($e) }
    }
    $index = 0
    $ranked = foreach ($e in $order) { [pscustomobject]@{ Event = $e; Position = $index++ } }
    return @($ranked | Sort-Object -Property @{ Expression = { $_.Event.T } }, @{ Expression = { $_.Position } } |
        ForEach-Object { $_.Event })
}

# Dopisuje zdarzenia ze stdout.txt do tabeli (klucz = pełny segment). Wołane co ułamek sekundy w trakcie
# gry: dwie instancje nadpisują sobie bajty tego pliku, więc linia widoczna teraz może zniknąć przy
# następnym zapisie drugiej instancji. Z $State (hashtable, stan między wywołaniami) czyta tylko bajty
# dopisane od ostatniego offsetu (niedokończona ostatnia linia czeka na resztę); plik krótszy niż offset
# (obcięty/zapisany od nowa) jest czytany od początku, a co 10 s robiony jest pełny odczyt, bo druga
# instancja potrafi zmienić bajty w środku pliku. Bez $State: pełny odczyt, tylko kompletne linie.
function Add-AutoMarkerCapture {
    param([hashtable]$Table, [string]$Path, [hashtable]$State, $LineStore = $null)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return }
    $offset = [long]0
    $carry = ''
    if ($null -ne $State) {
        if ($State.ContainsKey('Offset')) { $offset = [long]$State['Offset'] }
        if ($State.ContainsKey('Carry')) { $carry = [string]$State['Carry'] }
        $full = $State['FullAt']
        if ($null -eq $full -or ((Get-Date) - $full).TotalSeconds -ge 10) { $offset = 0; $carry = ''; $State['FullAt'] = Get-Date }
    }
    $text = ''
    $length = [long]0
    try {
        $stream = New-Object System.IO.FileStream($Path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read,
            ([System.IO.FileShare]::ReadWrite -bor [System.IO.FileShare]::Delete))
        try {
            $length = $stream.Length
            if ($length -lt $offset) { $offset = 0; $carry = '' }
            [void]$stream.Seek($offset, [System.IO.SeekOrigin]::Begin)
            $bytes = New-Object byte[] ($length - $offset)
            $read = 0
            while ($read -lt $bytes.Length) {
                $n = $stream.Read($bytes, $read, $bytes.Length - $read)
                if ($n -le 0) { break }
                $read += $n
            }
            $text = $carry + [System.Text.Encoding]::UTF8.GetString($bytes, 0, $read)
            $offset = $offset + $read
        } finally {
            $stream.Dispose()
        }
    } catch { return }
    $parts = @($text -split "`n")
    $tail = $parts[$parts.Count - 1]
    $complete = @()
    if ($parts.Count -gt 1) { $complete = @($parts[0..($parts.Count - 2)]) }
    if ($null -ne $State) { $State['Offset'] = $offset; $State['Carry'] = $tail }
    $trimmed = @($complete | ForEach-Object { $_.TrimEnd("`r") })
    foreach ($e in @(Get-AutoMarkerEvent -Line $trimmed)) {
        $Table["$($e.Run)|$($e.Slot)|$($e.T)|$($e.Ev)|$($e.Rest)|$($e.Truncated)"] = $e
    }
    # linie Lua (MF3RESYNC/MF3BRIDGE): segmenty, bez duplikatow (pelny odczyt co 10 s widzi je ponownie),
    # w kolejnosci pojawienia sie; $LineStore to OrderedDictionary (klucz = linia)
    if ($null -ne $LineStore) {
        foreach ($text in $trimmed) {
            # segment od kazdego "MF3RESYNC "/"MF3BRIDGE " (takze w srodku wiersza, po urwanym obcym wierszu)
            # do nastepnego znacznika (MF3AUTO/MF3RESYNC/MF3BRIDGE) albo konca wiersza
            $marks = @([regex]::Matches($text, 'MF3(AUTO|RESYNC|BRIDGE) '))
            for ($i = 0; $i -lt $marks.Count; $i++) {
                if ($marks[$i].Groups[1].Value -eq 'AUTO') { continue }
                $end = $text.Length
                if ($i + 1 -lt $marks.Count) { $end = $marks[$i + 1].Index }
                $segment = $text.Substring($marks[$i].Index, $end - $marks[$i].Index).TrimEnd()
                if (-not $LineStore.Contains($segment)) { $LineStore.Add($segment, $true) }
            }
        }
    }
}

# Zapisuje przechwycone w trakcie gry linie Lua do <Dir>\logs\stdout_captured.txt.
function Write-AutoCapturedLine {
    param($Ctx, [string]$Dir, [string[]]$Line)
    $logDir = Join-Path $Dir 'logs'
    New-Item -ItemType Directory -Force -Path $logDir | Out-Null
    Write-Mf3Text -Ctx $Ctx -Path (Join-Path $logDir 'stdout_captured.txt') -Text ((@($Line) -join "`r`n") + "`r`n")
}

# Zdarzenia sterownika z trzech źródeł: stdout.txt (wspólny dla obu instancji, linie mogą ginąć), zdarzenia
# zebrane z niego w trakcie gry (-Captured) i bridge.log (wiersze "auto tid=N: MF3AUTO ...", wysyłane przez
# IPC "auto.log:", osobne dla każdej instancji dzięki pid). Ta sama linia z kilku źródeł liczy się raz
# (kompletny segment wygrywa z urwanym); wynik posortowany po slocie i czasie.
function Get-AutoDriverEvent {
    param([hashtable]$Logs, [object[]]$Captured = @())
    $all = New-Object System.Collections.Generic.List[object]
    $all.AddRange([object[]]@(Get-AutoMarkerEvent -Line @($Logs['stdout.txt'])))
    foreach ($c in @($Captured)) { if ($null -ne $c) { $all.Add($c) } }
    $fromBridge = @(@($Logs['bridge.log']) | Where-Object { $_ -like '*MF3AUTO *' })
    $all.AddRange([object[]]@(Get-AutoMarkerEvent -Line $fromBridge))
    $merged = @(Merge-AutoMarkerEvent -Event $all.ToArray())
    $index = 0
    $ranked = foreach ($e in $merged) { [pscustomobject]@{ Slot = $e.Slot; T = $e.T; Index = $index++; Entry = $e } }
    return @($ranked | Sort-Object -Property Slot, T, Index | ForEach-Object { $_.Entry })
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
    param($Ctx, [string[]]$CapturedLine = @())
    $logs = @{ 'stdout.txt' = @(); 'bridge.log' = @(); 'commands.log' = @() }
    if (Test-Path -LiteralPath $Ctx.Layout.StdoutPath -PathType Leaf) {
        $logs['stdout.txt'] = @(Read-LogLine -Path $Ctx.Layout.StdoutPath)
    }
    # suma: koncowy plik + linie przechwycone w trakcie gry (bez tych, ktore plik juz ma)
    if (@($CapturedLine).Count -gt 0) {
        $have = @{}
        foreach ($l in @($logs['stdout.txt'])) { $have[[string]$l] = $true }
        $extra = @(@($CapturedLine) | Where-Object { -not $have.ContainsKey([string]$_) })
        $logs['stdout.txt'] = @(@($logs['stdout.txt']) + $extra)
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

# Do raportu: "plik:numer: tekst" dla pierwszych $Max trafień. Numer to pozycja w wczytanym zestawie
# (dla bridge.log i commands.log: najpierw rotowany .1, potem bieżący). Brak linii w zestawie = "plik:?:".
function Get-AutoEvidenceLine {
    param([string]$File, [string[]]$Source, [string[]]$Hit, [int]$Max = 3, [int]$Width = 200)
    $out = @()
    $used = @{}
    $all = @($Source)
    foreach ($text in @($Hit | Select-Object -First $Max)) {
        $start = 0
        if ($used.ContainsKey($text)) { $start = $used[$text] + 1 }
        $found = -1
        for ($i = $start; $i -lt $all.Count; $i++) { if ($all[$i] -ceq $text) { $found = $i; break } }
        if ($found -lt 0) {
            for ($i = 0; $i -lt $all.Count; $i++) { if ($all[$i].Contains($text)) { $found = $i; break } }
        }
        $shown = [string]$text
        if ($shown.Length -gt $Width) { $shown = $shown.Substring(0, $Width) + '...' }
        if ($found -ge 0) { $used[$text] = $found; $out += "${File}:$($found + 1): $shown" }
        else { $out += "${File}:?: $shown" }
    }
    return $out
}

# Punkt type=abort: przyczyna przerwania resyncu z logów mostka (formaty: zadanie 2, docs/testing/AUTOMATION.md).
function Test-AutoAbortReason {
    param($Check, [hashtable]$Logs)
    $file = 'bridge.log'
    $lines = @()
    if ($Logs.ContainsKey($file)) { $lines = @($Logs[$file]) }
    $pattern = 'resync provider: \S+ FAILED|host resync ABORTED|host resync client failed|client resync FAILED'
    $hits = @($lines | Where-Object { $_ -match $pattern })
    $parts = @()
    foreach ($text in $hits) {
        if ($text -match 'host resync ABORTED tid=(\d+) attempt=(\d+) retry=(\d+) reason=(\S+)') {
            $parts += "host ABORTED tid=$($Matches[1]) próba $($Matches[2]) reason=$($Matches[4])"
        } elseif ($text -match 'host resync client failed tid=(\d+) client=(\d+) reason=(\S+)') {
            $parts += "klient $($Matches[2]) nie dokończył reason=$($Matches[3])"
        } elseif ($text -match 'client resync FAILED tid=(\d+) reason=(\S+)') {
            $parts += "join FAILED reason=$($Matches[2])"
        } elseif ($text -match 'resync provider: (\S+) FAILED(.*)$') {
            $op = $Matches[1]
            $tail = $Matches[2]
            $info = @()
            foreach ($key in @('stage', 'err', 'detail', 'path', 'size', 'win32')) {
                if ($tail -match "\s$key=(\S+)") { $info += "$key=$($Matches[1])" }
            }
            $parts += "provider $op FAILED " + ($info -join ' ')
        }
    }
    $status = 'INFO'
    $evidence = "brak linii ABORTED/FAILED w $file ($($lines.Count) linii)"
    $evLines = @("${file}: brak trafień (przeszukano $($lines.Count) linii)")
    if ($hits.Count -gt 0) {
        $status = 'WARN'
        $evidence = ($parts -join '; ')
        $evLines = @(Get-AutoEvidenceLine -File $file -Source $lines -Hit $hits -Max 8 -Width 300)
    }
    $title = [string](Get-AutoProp -Object $Check -Name 'title' -Default $Check.id)
    return [pscustomobject]@{ Id = [string]$Check.id; Title = $title; Status = $status; Count = $hits.Count
        Evidence = $evidence; EvidenceLines = $evLines; Note = [string](Get-AutoProp -Object $Check -Name 'note' -Default '') }
}

# Typy punktów (pole 'type'): log | driver | exit | abort | file | common.
#   file:   pliki w folderze (dir: mf3 | userdata, sub: podfolder, glob, recurse, nonempty), tylko zmienione
#           po starcie scenariusza (Since); wymaga Dirs (UserData, Mf3).
#   common: jak log, ale 'pattern' ma nazwane grupy (?<nazwa>...); liczy wartości grup (np. tick i seq)
#           występujące w KAŻDEJ instancji (dwie instancje: ten sam autozapis, ten sam tick).
function Test-AutoCheck {
    param($Check, [hashtable]$Logs, [hashtable]$Pids, $Events, [hashtable]$ExitCodes, [int]$Instances,
        [hashtable]$Dirs = @{}, $Since = $null)
    if ([string](Get-AutoProp -Object $Check -Name 'type' -Default 'log') -eq 'abort') {
        return (Test-AutoAbortReason -Check $Check -Logs $Logs)
    }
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
    $evLines = @()
    $evFile = ''
    $evSource = @()
    $searched = 0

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
        $evLines = @($evidence)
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
        $evLines = @($evidence)
    } elseif ($type -eq 'pair') {
        # Values of one key that both instances logged must be equal (the pattern has the named groups
        # 'key' and 'val'; the last value per key and slot counts). Used to compare the balance and the
        # size of the road network of the two games after a build.
        $file = [string](Get-AutoProp -Object $Check -Name 'file' -Default 'bridge.log')
        $regex = [string]$Check.pattern
        $slots = @(1)
        if ($Instances -gt 1) { $slots = @(1, 2) }
        $perSlot = @{}
        foreach ($n in $slots) {
            $values = @{}
            foreach ($line in @(Get-AutoSlotLine -Logs $Logs -File $file -Slot $n -Pids $Pids)) {
                $m = [regex]::Match([string]$line, $regex)
                if ($m.Success) { $values[$m.Groups['key'].Value] = $m.Groups['val'].Value }
            }
            $perSlot[$n] = $values
        }
        $common = @()
        $differ = @()
        if ($slots.Count -gt 1) {
            foreach ($key in @($perSlot[1].Keys | Sort-Object)) {
                if ($perSlot[2].ContainsKey($key)) {
                    $common += $key
                    if ([string]$perSlot[1][$key] -ne [string]$perSlot[2][$key]) {
                        $differ += "$key slot1=$($perSlot[1][$key]) slot2=$($perSlot[2][$key])"
                    }
                }
            }
        }
        $count = $common.Count
        if ($differ.Count -gt 0) {
            $evidence = 'differ: ' + ($differ -join '; ')
        } elseif ($count -gt 0) {
            $evidence = "equal on both instances: $($common -join ', ')"
        } else {
            $evidence = 'no key reported by both instances (slot 1: ' + @($perSlot[1].Keys).Count + $(if ($slots.Count -gt 1) { ', slot 2: ' + @($perSlot[2].Keys).Count } else { '' }) + ')'
        }
        $ok = ($count -ge [int]$min) -and ($differ.Count -eq 0)
        $evLines = @($evidence)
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
        $evLines = @($evidence)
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
            $evFile = 'stdout.txt'
            if ($Logs.ContainsKey($evFile)) { $evSource = @($Logs[$evFile]) }
            $searched = @($Events).Count
        } else {
            $file = [string](Get-AutoProp -Object $Check -Name 'file' -Default 'bridge.log')
            $regex = [string]$Check.pattern
            $evFile = $file
            if ($Logs.ContainsKey($file)) { $evSource = @($Logs[$file]); $searched = $evSource.Count }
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
        if ($count -gt 0) {
            $evLines = @(Get-AutoEvidenceLine -File $evFile -Source $evSource -Hit @($matched))
        } else {
            $what = "${evFile}: brak trafień (przeszukano $searched linii"
            if ($type -eq 'driver') { $what = "${evFile}: brak zdarzeń ev=$($Check.ev) (przeszukano $searched zdarzeń sterownika" }
            if ($reason) { $what += "; $reason" }
            $evLines = @($what + ')')
        }
    }
    if ($evidence.Length -gt 220) { $evidence = $evidence.Substring(0, 220) + '...' }

    if ($type -eq 'log' -and $evFile -eq 'stdout.txt' -and $Instances -gt 1 -and $count -eq 0 -and $null -eq $max -and $level -eq 'fail') {
        # wspolny stdout.txt: brak trafienia moze oznaczac zgubiona linie (zakaz wystapienia, max, zostaje FAIL)
        $level = 'warn'
        $note = ($note + ' (stdout.txt wspólny dla instancji: linie mogą być niepełne)').Trim()
    }
    $status = 'PASS'
    if ($level -eq 'info') {
        $status = 'INFO'
    } elseif (-not $ok) {
        if ($level -eq 'warn') { $status = 'WARN' } else { $status = 'FAIL' }
    }
    return [pscustomobject]@{ Id = $id; Title = $title; Status = $status; Count = $count; Evidence = $evidence
        EvidenceLines = $evLines; Note = $note }
}

# Punkty wspólne dla każdego scenariusza: sterownik wystartował, scenariusz się skończył, gra nie padła.
function Get-AutoImplicitResult {
    param($Events, $Wait, [int]$Instances, [string[]]$NewCrashFile, [string[]]$UnattributedCrashFile = @())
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
    } elseif (@($UnattributedCrashFile).Count -gt 0) {
        $crashStatus = 'WARN'
        $crashEvidence = 'pliki w crash_dump bez przypisania do instancji testowej (' + (@($UnattributedCrashFile) -join ', ') +
            '), a działa inna gra (TransportFever3.exe spoza testu): mogą być jej; sprawdź ręcznie'
    }
    $results += [pscustomobject]@{ Id = 'G.crashdump'; Title = 'gra nie zostawiła zrzutu awarii'; Status = $crashStatus
        Count = @($NewCrashFile).Count + @($UnattributedCrashFile).Count; Evidence = $crashEvidence; Note = '' }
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
    $evidenceItems = @($Result | Where-Object { $_.Status -in 'FAIL', 'WARN' })
    if ($evidenceItems.Count -gt 0) {
        $lines += ''
        $lines += '## Dowody (FAIL i WARN)'
        $lines += ''
        foreach ($item in $evidenceItems) {
            $lines += "- **$($item.Id)** ($($item.Status)): $(ConvertTo-AutoTableCell -Text $item.Title)"
            $evLines = @(Get-AutoProp -Object $item -Name 'EvidenceLines' -Default @())
            if ($evLines.Count -eq 0 -and $item.Evidence) { $evLines = @([string]$item.Evidence) }
            foreach ($ev in $evLines) { $lines += '  - ' + (ConvertTo-AutoTableCell -Text $ev) }
        }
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

# Zmienne środowiska procesu gry z pola 'env' slotu (np. MF3_AUTO_MENU_LOBBY, MF3_UI_PROBE_MODE). Znaczniki
# {SAVE} i {SAVE2} w wartości = nazwy zapisów z -Save i -Save2. Tylko nazwy MF3_*: skrypt nie dotyka cudzych
# zmiennych.
function Get-AutoSlotEnv {
    param($Scenario, [int]$SlotNumber, [string]$Save = '', [string]$Save2 = '')
    $table = @{}
    $slot = @($Scenario.slots)[$SlotNumber - 1]
    $spec = Get-AutoProp -Object $slot -Name 'env' -Default $null
    if ($null -eq $spec) { return $table }
    foreach ($prop in $spec.PSObject.Properties) {
        $table[$prop.Name] = ([string]$prop.Value).Replace('{SAVE2}', $Save2).Replace('{SAVE}', $Save)
    }
    return $table
}

# Opcje, których wymagają znaczniki w polu 'env' slotów, a których brak (np. {SAVE2} bez -Save2): scenariusz
# jest wtedy pomijany, bo bez nazwy zapisu nie ma czego testować.
function Get-AutoMissingSaveOption {
    param($Scenario, [string]$Save2 = '')
    $missing = @()
    foreach ($slot in @($Scenario.slots)) {
        $spec = Get-AutoProp -Object $slot -Name 'env' -Default $null
        if ($null -eq $spec) { continue }
        foreach ($prop in $spec.PSObject.Properties) {
            if ([string]$prop.Value -like '*{SAVE2}*' -and -not $Save2 -and $missing -notcontains '-Save2') { $missing += '-Save2' }
        }
    }
    return $missing
}

function Start-AutoInstance {
    param([string]$ExePath, [string]$WorkDir, [string]$ConfigPath, [string]$ScriptUri, [hashtable]$ExtraEnv = @{})
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $ExePath
    $info.WorkingDirectory = $WorkDir
    $info.UseShellExecute = $false
    # --script musi być pierwszym argumentem (docs/spike_40444.md §11)
    $info.Arguments = '--script "' + $ScriptUri + '"'
    if ($ConfigPath) { $info.EnvironmentVariables['MF3_CONFIG'] = $ConfigPath }
    elseif ($info.EnvironmentVariables.ContainsKey('MF3_CONFIG')) { $info.EnvironmentVariables.Remove('MF3_CONFIG') }
    foreach ($key in $ExtraEnv.Keys) { $info.EnvironmentVariables[[string]$key] = [string]$ExtraEnv[$key] }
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

# Czy plik z crash_dump to ślad awarii. Pomijane: stdout.txt i log startowy hosta gry
# (<uuid>_<nr>.txt, [GRA] 2026-12-04: powstaje przy każdym starcie i kończy się w chwili startu drugiej instancji).
function Test-AutoCrashFileName {
    param([string]$Name)
    if ($Name -eq 'stdout.txt') { return $false }
    if ($Name -match '^[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}_\d+\.txt$') { return $false }
    return $true
}

# Zawartość error.json i <uuid>_<nr>.json bez ConvertFrom-Json (prawdziwe pliki gry mają pustą nazwę właściwości,
# której pwsh nie parsuje): typ i licznik z bloku "errorInfo", uid sesji z "sessionInfo". [GRA] 2026-12-04:
# error.json z "type": "ping", "count": 0 to rutynowy zapis, nie awaria; awarie mają type crash/error i count >= 1.
function Get-AutoCrashJsonInfo {
    param([string]$Path)
    $info = [pscustomobject]@{ Parsed = $false; Type = ''; Count = -1; Uid = ''; MinidumpId = ''; IsPing = $false; Started = $null }
    try { $text = [System.IO.File]::ReadAllText($Path) } catch { return $info }
    $a = $text.IndexOf('"errorInfo"', [System.StringComparison]::Ordinal)
    if ($a -lt 0) { return $info }
    $b = $text.IndexOf('"gameInfo"', $a, [System.StringComparison]::Ordinal)
    if ($b -lt 0) { $b = $text.Length }
    $block = $text.Substring($a, $b - $a)
    $typeMatch = [regex]::Match($block, '"type"\s*:\s*"([^"]*)"')
    $countMatch = [regex]::Match($block, '"count"\s*:\s*(\d+)')
    if (-not $typeMatch.Success -or -not $countMatch.Success) { return $info }
    $info.Parsed = $true
    $info.Type = $typeMatch.Groups[1].Value
    $info.Count = [int]$countMatch.Groups[1].Value
    $info.MinidumpId = [regex]::Match($block, '"minidumpId"\s*:\s*"([0-9a-fA-F-]*)"').Groups[1].Value.ToLowerInvariant()
    $info.Uid = [regex]::Match($text, '"uid"\s*:\s*"([0-9a-fA-F-]{36})"').Groups[1].Value.ToLowerInvariant()
    $info.IsPing = ($info.Type -eq 'ping' -and $info.Count -eq 0)
    # sessionInfo.started: czas startu sesji gry, UTC ("yyyy-MM-dd HH:mm:ssZ")
    $startMatch = [regex]::Match($text, '"started"\s*:\s*"([^"]*)"')
    if ($startMatch.Success) {
        $parsed = [datetime]::MinValue
        if ([datetime]::TryParseExact($startMatch.Groups[1].Value, 'yyyy-MM-dd HH:mm:ss\Z', [System.Globalization.CultureInfo]::InvariantCulture,
                [System.Globalization.DateTimeStyles]::AssumeUniversal -bor [System.Globalization.DateTimeStyles]::AdjustToUniversal, [ref]$parsed)) {
            $info.Started = $parsed
        }
    }
    return $info
}

# Czy działa jakaś inna gra (TransportFever3.exe) niż instancje testowe, które po scenariuszu już nie żyją.
function Test-AutoOtherGameRunning {
    return (@(Get-Process -Name 'TransportFever3' -ErrorAction SilentlyContinue).Count -gt 0)
}

# Nowe pliki w crash_dump (po starcie scenariusza, bez pingów) i ich przypisanie do instancji testowych.
# crash_dump jest wspólny dla wszystkich instalacji gry. [GRA 2026-12-04] log startowy <uuid>_1000.txt niesie uuid
# POPRZEDNIEJ sesji, więc uuid testowej sesji pojawia się w txt tylko gdy obsługa awarii zapisze własny
# <uuid>_<nr>.txt; nie wolno na tym opierać wykrycia awarii.
# - Bez innej działającej gry (Test-AutoOtherGameRunning po scenariuszu): KAŻDY nowy plik awarii = Crash (FAIL).
# - Z inną grą: Crash, gdy uuid sesji jest wśród <uuid>_<nr>.txt z okna testu; pomijany tylko plik, który
#   dowodnie jest cudzy (sessionInfo.started przed startem scenariusza); reszta (nowsza sesja, brak czasu,
#   brak uuid) = Unattributed (WARN z wyjaśnieniem), nigdy ignorowana.
# Uuid sesji: z nazwy <uuid>_<nr>.json; error.json: sessionInfo.uid; .dmp: sesja json, którego minidumpId to nazwa.
function Get-AutoCrashReport {
    param($Ctx, [datetime]$Since, [bool]$OtherGameRunning)
    $result = [pscustomobject]@{ Crash = @(); Unattributed = @(); TestSessions = 0 }
    $dir = Split-Path -Parent $Ctx.Layout.StdoutPath
    if (-not (Test-Path -LiteralPath $dir -PathType Container)) { return $result }
    $uuid = '[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}'
    $sinceUtc = $Since.ToUniversalTime()
    $files = @(Get-ChildItem -LiteralPath $dir -File -ErrorAction SilentlyContinue)
    $testSet = @{}
    foreach ($file in $files) {
        if ($file.Name -match "^($uuid)_\d+\.txt$" -and $file.CreationTime -ge $Since) { $testSet[$Matches[1].ToLowerInvariant()] = $true }
    }
    $recent = @($files | Where-Object { $_.LastWriteTime -ge $Since })
    $dumpOwner = @{}
    $infoByName = @{}
    foreach ($file in @($recent | Where-Object { $_.Extension -eq '.json' })) {
        $info = Get-AutoCrashJsonInfo -Path $file.FullName
        $infoByName[$file.Name] = $info
        if ($info.MinidumpId) { $dumpOwner[$info.MinidumpId] = $info }
    }
    $crash = @()
    $unattributed = @()
    foreach ($file in $recent) {
        if (-not (Test-AutoCrashFileName -Name $file.Name)) { continue }
        $session = ''
        $started = $null
        if ($file.Extension -eq '.json') {
            $info = $infoByName[$file.Name]
            if ($info.IsPing) { continue }
            $started = $info.Started
            if ($file.Name -match "^($uuid)_\d+\.json$") { $session = $Matches[1].ToLowerInvariant() } else { $session = $info.Uid }
        } elseif ($file.Extension -eq '.dmp' -and $file.BaseName -match "^$uuid$") {
            $key = $file.BaseName.ToLowerInvariant()
            if ($dumpOwner.ContainsKey($key)) {
                $owner = $dumpOwner[$key]
                $started = $owner.Started
                $session = $owner.Uid
            }
        }
        if (-not $OtherGameRunning) { $crash += $file.Name }
        elseif ($session -and $testSet.ContainsKey($session)) { $crash += $file.Name }
        elseif ($null -ne $started -and $started -lt $sinceUtc) { continue }
        else { $unattributed += $file.Name }
    }
    $result.Crash = $crash
    $result.Unattributed = $unattributed
    $result.TestSessions = $testSet.Count
    return $result
}
# ----------------------------------------------------------------------------------------------
# Wstrzyknięte kliknięcia w okno gry (D-150): scenariusz slotu może mieć `clicks`
# ----------------------------------------------------------------------------------------------

# Plan kliknięć jednego slotu z wpisu `clicks` scenariusza. Pola wpisu: after (regex linii bridge.log tej instancji,
# po której zaczyna się odliczanie), until (regex linii, po której kończą się kliknięcia), delay_s, every_s, max,
# x i y (ułamek obszaru klienta okna, 0..1).
function New-AutoClickPlan {
    param($Entry, [int]$Slot, [int]$ProcessId)
    return @{
        Slot = $Slot
        ProcessId = $ProcessId
        After = [string](Get-AutoProp -Object $Entry -Name 'after' -Default '.')
        Until = [string](Get-AutoProp -Object $Entry -Name 'until' -Default '')
        DelayS = [double](Get-AutoProp -Object $Entry -Name 'delay_s' -Default 20)
        EveryS = [double](Get-AutoProp -Object $Entry -Name 'every_s' -Default 10)
        Max = [int](Get-AutoProp -Object $Entry -Name 'max' -Default 8)
        X = [double](Get-AutoProp -Object $Entry -Name 'x' -Default 0.5)
        Y = [double](Get-AutoProp -Object $Entry -Name 'y' -Default 0.5)
        TriggerAt = $null
        LastAt = $null
        Count = 0
        Done = $false
    }
}

# Czy w tej chwili trzeba kliknąć. Czysta funkcja stanu planu: oznacza plan jako zakończony po `until` albo po `max`
# kliknięciach. Wołający po kliknięciu zwiększa Count i ustawia LastAt (Register-AutoClick).
function Test-AutoClickDue {
    param($Plan, [string[]]$Line, [datetime]$Now)
    if ($Plan.Done) { return $false }
    $lines = @($Line)
    if ($Plan.Until -and @($lines | Where-Object { $_ -match $Plan.Until }).Count -gt 0) { $Plan.Done = $true; return $false }
    if ($Plan.Count -ge $Plan.Max) { $Plan.Done = $true; return $false }
    if ($null -eq $Plan.TriggerAt) {
        if (@($lines | Where-Object { $_ -match $Plan.After }).Count -eq 0) { return $false }
        $Plan.TriggerAt = $Now
    }
    if ($Now -lt $Plan.TriggerAt.AddSeconds($Plan.DelayS)) { return $false }
    if ($null -ne $Plan.LastAt -and ($Now - $Plan.LastAt).TotalSeconds -lt $Plan.EveryS) { return $false }
    return $true
}

function Register-AutoClick {
    param($Plan, [datetime]$Now)
    $Plan.Count = [int]$Plan.Count + 1
    $Plan.LastAt = $Now
}

# Jedno kliknięcie lewym przyciskiem w obszar klienta okna procesu. Zwraca tekst wyniku ("ok x=.. y=.." albo powód).
# [HIPOTEZA]: okno gry nie jest w trybie wyłącznego pełnego ekranu (inaczej SetCursorPos/mouse_event trafiają gdzie indziej).
function Invoke-AutoWindowClick {
    param($Process, [double]$FractionX, [double]$FractionY)
    if (-not ('Mf3ClickNative' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class Mf3ClickNative {
    [StructLayout(LayoutKind.Sequential)] private struct RECT { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] private struct POINT { public int X, Y; }
    [DllImport("user32.dll")] private static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] private static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] private static extern bool ClientToScreen(IntPtr h, ref POINT p);
    [DllImport("user32.dll")] private static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] private static extern bool ShowWindow(IntPtr h, int cmd);
    [DllImport("user32.dll")] private static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] private static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] private static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extra);
    [DllImport("user32.dll")] private static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
    public static string Click(IntPtr hwnd, double fx, double fy) {
        if (hwnd == IntPtr.Zero) return "no_window";
        SetProcessDPIAware();
        if (IsIconic(hwnd)) ShowWindow(hwnd, 9);
        keybd_event(0x12, 0, 0, UIntPtr.Zero);
        keybd_event(0x12, 0, 2, UIntPtr.Zero);
        SetForegroundWindow(hwnd);
        System.Threading.Thread.Sleep(300);
        RECT r;
        if (!GetClientRect(hwnd, out r)) return "no_client_rect";
        int w = r.Right - r.Left, h = r.Bottom - r.Top;
        if (w < 100 || h < 100) return "client_too_small " + w + "x" + h;
        POINT p; p.X = (int)(w * fx); p.Y = (int)(h * fy);
        if (!ClientToScreen(hwnd, ref p)) return "no_screen_point";
        SetCursorPos(p.X, p.Y);
        System.Threading.Thread.Sleep(150);
        mouse_event(0x0002, 0, 0, 0, UIntPtr.Zero);
        System.Threading.Thread.Sleep(80);
        mouse_event(0x0004, 0, 0, 0, UIntPtr.Zero);
        return "ok x=" + p.X + " y=" + p.Y + " client=" + w + "x" + h;
    }
}
'@
    }
    try { $Process.Refresh() } catch { Write-Verbose 'Refresh failed' }
    return [Mf3ClickNative]::Click([IntPtr]$Process.MainWindowHandle, $FractionX, $FractionY)
}

# Przechodzi po planach: czyta bridge.log, linie każdej instancji (po pid) i klika, gdy plan tego chce.
function Invoke-AutoClickPlan {
    param($Plan, $Instances, $Ctx, [datetime]$Now)
    $paths = @(Get-AutoLogPath -Dir $Ctx.Layout.Mf3Dir -Name 'bridge.log')
    if ($paths.Count -eq 0) { return }
    $all = @()
    foreach ($path in $paths) {
        try { $all += @(Read-LogLine -Path $path) } catch { Write-Verbose "bridge.log not readable: $path" }
    }
    $groups = Split-LogByPid -Line $all
    foreach ($entry in @($Plan)) {
        if ($entry.Done) { continue }
        $own = @()
        if ($groups.ContainsKey("$($entry.ProcessId)")) { $own = @($groups["$($entry.ProcessId)"]) }
        if (-not (Test-AutoClickDue -Plan $entry -Line $own -Now $Now)) { continue }
        $instance = @($Instances | Where-Object { $_.Slot -eq $entry.Slot })[0]
        if ($null -eq $instance -or $instance.Process.HasExited) { continue }
        $result = Invoke-AutoWindowClick -Process $instance.Process -FractionX $entry.X -FractionY $entry.Y
        Register-AutoClick -Plan $entry -Now $Now
        Write-Info ("  slot {0}: kliknięcie {1}/{2}: {3}" -f $entry.Slot, $entry.Count, $entry.Max, $result)
    }
}

# Czeka, aż wszystkie instancje wyjdą. Zwraca @{ Reason; ElapsedSec; ExitCodes; Dumps }.
# Reason: exited | timeout | stall | hang.
function Wait-AutoRun {
    param($Instances, $Ctx, [int]$TimeoutSec, [int]$StallSec, [string]$DumpDir, [bool]$MakeDump, [bool]$FullDump, [int]$PollMs = 500, $ClickPlan = @())
    $started = Get-Date
    $lastClickCheck = Get-Date
    $lastSize = -1
    $lastActivity = Get-Date
    $lastProgress = Get-Date
    $reason = 'exited'
    $dumps = @()
    $captured = @{}
    $captureState = @{}
    $capturedLines = New-Object System.Collections.Specialized.OrderedDictionary
    while ($true) {
        # wspólny stdout.txt: zbieraj zdarzenia sterownika na bieżąco, zanim druga instancja nadpisze bajty
        Add-AutoMarkerCapture -Table $captured -Path $Ctx.Layout.StdoutPath -State $captureState -LineStore $capturedLines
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
        if (@($ClickPlan).Count -gt 0 -and ($now - $lastClickCheck).TotalSeconds -ge 2) {
            $lastClickCheck = $now
            Invoke-AutoClickPlan -Plan $ClickPlan -Instances $alive -Ctx $Ctx -Now $now
        }
        if (($now - $lastProgress).TotalSeconds -ge 20) {
            $lastProgress = $now
            $tail = @(Get-AutoMarkerEvent -Line (Read-AutoTailLine -Path $Ctx.Layout.StdoutPath))
            $lastEvent = '-'
            if ($tail.Count -gt 0) { $lastEvent = ($tail[$tail.Count - 1].Raw -replace '^.*MF3AUTO ', '') }
            Write-Info ("  [{0,4:N0} s] działa: {1}; ostatnie zdarzenie: {2}" -f $elapsed, $alive.Count, $lastEvent)
        }
        Start-Sleep -Milliseconds $PollMs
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
        MarkerEvents = @($captured.Values)
        CapturedLines = @($capturedLines.Keys)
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

# ----------------------------------------------------------------------------------------------
# Measurement of the v1 criterion (D-159): run without MF3, report
# ----------------------------------------------------------------------------------------------

# The save of a scenario: "save": "base" takes -BaseSave (a copy of the save without the MF3 mods
# enabled), and -Save when -BaseSave is not given. Base = $true only when -BaseSave was used.
function Get-AutoScenarioSave {
    param($Scenario, [hashtable]$Opt)
    $kind = [string](Get-AutoProp -Object $Scenario -Name 'save' -Default 'main')
    $base = [string](Get-AutoProp -Object $Opt -Name 'BaseSave' -Default '')
    if ($kind -eq 'base' -and $base) { return [pscustomobject]@{ Name = $base; Base = $true } }
    return [pscustomobject]@{ Name = [string](Get-AutoProp -Object $Opt -Name 'Save' -Default ''); Base = $false }
}

# "native": "off": the native files that mf3_dev installed (version.dll, mf3_bridge.dll) leave the game
# folder for the run, so the game runs without the MF3 hooks. Only a file that the mf3_dev state lists
# and that is still its installed copy (SHA-256) is moved; an original that mf3_dev backed up is put in
# its place meanwhile. Nothing is moved when a native file of the game folder is not mf3_dev's
# (Unmanaged): the run is then skipped, because the measurement would not be without MF3.
function Suspend-AutoNativeFile {
    param($Ctx, [string]$ParkDir)
    $state = Read-State -Ctx $Ctx
    $plan = @()
    $unmanaged = @()
    $known = @{}
    foreach ($entry in @($state.files)) {
        $name = [string](Get-AutoProp -Object $entry -Name 'name' -Default '')
        if (-not $name) { continue }
        $known[$name] = $true
        $target = Join-Path $Ctx.GameDir $name
        if (-not (Test-Path -LiteralPath $target -PathType Leaf)) { continue }
        $installed = [string](Get-AutoProp -Object $entry -Name 'installedSha256' -Default '')
        $sha = Get-Sha256 -Path $target
        if (-not $installed -or $sha -ne $installed) { $unmanaged += $name; continue }
        $plan += [pscustomobject]@{ Name = $name; Target = $target; Park = (Join-Path $ParkDir $name); Sha = $sha
            Existed = [bool](Get-AutoProp -Object $entry -Name 'existed' -Default $false)
            Original = [string](Get-AutoProp -Object $entry -Name 'originalSha256' -Default '') }
    }
    if (-not $known.ContainsKey('mf3_bridge.dll') -and (Test-Path -LiteralPath (Join-Path $Ctx.GameDir 'mf3_bridge.dll') -PathType Leaf)) {
        $unmanaged += 'mf3_bridge.dll'
    }
    if ($unmanaged.Count -gt 0) { return [pscustomobject]@{ Parked = @(); Unmanaged = $unmanaged } }
    $parked = @()
    foreach ($item in $plan) {
        Copy-Mf3File -Ctx $Ctx -Source $item.Target -Destination $item.Park
        if (-not $Ctx.DryRun -and (Get-Sha256 -Path $item.Park) -ne $item.Sha) {
            throw "Kopia '$($item.Park)' ma inny SHA-256 niż '$($item.Target)'. Przerywam."
        }
        if ($item.Existed) {
            $backup = Join-Path (Join-Path $Ctx.Layout.BackupDir 'files') $item.Name
            Copy-Mf3File -Ctx $Ctx -Source $backup -Destination $item.Target
        } else {
            Remove-Mf3Path -Ctx $Ctx -Path $item.Target
        }
        $parked += $item
        Write-Info "  $($item.Name): poza katalogiem gry na czas pomiaru bez MF3 ($($item.Park))"
    }
    return [pscustomobject]@{ Parked = $parked; Unmanaged = @() }
}

# Puts the parked native files back (SHA-256 checked) and removes the parked copies. A file that
# cannot be put back stays parked with a warning (mf3_dev restore then restores the original).
function Resume-AutoNativeFile {
    param($Ctx, $Parked)
    $back = 0
    foreach ($item in @($Parked)) {
        try {
            Copy-Mf3File -Ctx $Ctx -Source $item.Park -Destination $item.Target
            if (-not $Ctx.DryRun -and (Get-Sha256 -Path $item.Target) -ne $item.Sha) {
                throw "SHA-256 '$($item.Target)' po przywróceniu różni się od zainstalowanej kopii"
            }
            Remove-Mf3Path -Ctx $Ctx -Path $item.Park
            $back++
        } catch {
            Write-Warn "nie udało się przywrócić $($item.Name) z $($item.Park): $($_.Exception.Message). Kopia zostaje; tools\mf3_dev.ps1 install albo restore."
        }
    }
    return $back
}

# Python for tools/mf3_v1_report.py: py, python or python3 on PATH; empty when none.
function Get-AutoPython {
    foreach ($name in 'py', 'python', 'python3') {
        $cmd = Get-Command -Name $name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($null -ne $cmd) { return [string]$cmd.Source }
    }
    return ''
}

# After the scenarios: tools/mf3_v1_report.py over the run folders of the scenarios with "metrics"
# (session runs and the first baseline run). Returns the Markdown of the report, or '' when there is
# nothing to report or no Python.
function Invoke-AutoV1Report {
    param($Outcome, [string]$RunDir)
    $measured = @(@($Outcome) | Where-Object {
            (Get-AutoProp -Object $_ -Name 'Metrics' -Default '') -and $_.Verdict -notin 'SKIP', 'DRYRUN' -and
            (Test-Path -LiteralPath (Join-Path $_.Dir 'driver.txt') -PathType Leaf)
        })
    $sessions = @($measured | Where-Object { $_.Metrics -eq 'session' })
    $baseline = @($measured | Where-Object { $_.Metrics -eq 'baseline' }) | Select-Object -First 1
    if ($sessions.Count -eq 0 -and $null -eq $baseline) { return '' }
    $python = Get-AutoPython
    if (-not $python) {
        Write-Warn 'brak Pythona w PATH: raport kryterium v1 nie powstał (python tools/mf3_v1_report.py --session <folder> --baseline <folder>).'
        return ''
    }
    $out = Join-Path $RunDir 'v1_report.md'
    $arguments = @()
    if ((Split-Path -Leaf $python) -like 'py*.exe' -and (Split-Path -Leaf $python) -notlike 'python*') { $arguments += '-3' }
    $arguments += @('-I', (Join-Path $PSScriptRoot 'mf3_v1_report.py'))
    foreach ($item in $sessions) { $arguments += @('--session', $item.Dir) }
    if ($null -ne $baseline) { $arguments += @('--baseline', $baseline.Dir) }
    $arguments += @('--out', $out, '--json', (Join-Path $RunDir 'v1_report.json'))
    try {
        & $python @arguments | ForEach-Object { Write-Info "  $_" }
        if ($LASTEXITCODE -ne 0) { throw "kod wyjścia $LASTEXITCODE" }
        Write-Info "Raport kryterium v1: $out"
        return [System.IO.File]::ReadAllText($out, [System.Text.Encoding]::UTF8).TrimEnd()
    } catch {
        Write-Warn "raport kryterium v1 nie powstał: $($_.Exception.Message)"
        return ''
    }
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

    $missingMod = @(Get-AutoMissingMod -Spec @(Get-AutoModSpec -Scenario $Scenario))
    if ($missingMod.Count -gt 0) {
        $hint = "brak: $($missingMod -join ', ') (w tym drzewie repo; mod jest na innej gałęzi? uruchom skrypt z drzewa, które go zawiera)"
        Write-Warn "  POMINIĘTY: $hint"
        return [pscustomobject]@{ Id = $id; Title = "$([string]$Scenario.title) [pominięty, $hint]"; Verdict = 'SKIP'; Result = @(); Dir = $dir }
    }

    $missingSave = @(Get-AutoMissingSaveOption -Scenario $Scenario -Save2 ([string](Get-AutoProp -Object $Opt -Name 'Save2' -Default '')))
    if ($missingSave.Count -gt 0) {
        $hint = "brak: $($missingSave -join ', ') (nazwa drugiego zapisu w zmiennych środowiska scenariusza)"
        Write-Warn "  POMINIĘTY: $hint"
        return [pscustomobject]@{ Id = $id; Title = "$([string]$Scenario.title) [pominięty, $hint]"; Verdict = 'SKIP'; Result = @(); Dir = $dir }
    }

    $metrics = [string](Get-AutoProp -Object $Scenario -Name 'metrics' -Default '')
    $nativeOff = [string](Get-AutoProp -Object $Scenario -Name 'native' -Default 'on') -eq 'off'
    $chosen = Get-AutoScenarioSave -Scenario $Scenario -Opt $Opt
    $save = $chosen.Name
    if ($nativeOff -and -not $chosen.Base) {
        Write-Warn "  bez -BaseSave pomiar bez MF3 bierze -Save: mody Lua MF3 zapisu działają, wyłączona jest tylko część natywna"
    }

    $staging = Join-Path $RunDir "_staging_$id"
    New-Item -ItemType Directory -Force -Path $staging | Out-Null
    $modDir = New-AutoStagingMod -Root $staging -Template $Template -Scenario $Scenario -RunId $runId -Save $save -TimeoutScale $Opt.TimeoutScale
    $mods = @($modDir)
    foreach ($spec in @(Get-AutoModSpec -Scenario $Scenario)) {
        $mods += New-AutoExtraMod -Spec $spec -Root (Join-Path $staging 'extra')
    }

    # instalacja modów (DLL zostały zainstalowane wcześniej, raz na całe wywołanie)
    $installCtx = Resolve-Option -Raw @{ Command = 'install'; GameDir = $Ctx.GameDir; UserDataDir = $Ctx.UserDataDir; Mod = $mods; DryRun = $Ctx.DryRun }
    Invoke-InstallCommand -Ctx $installCtx | Out-Null

    # config per instancja (MF3_CONFIG), osobny plik na slot
    $savePath = Find-AutoSaveFile -UserDataDir $Ctx.UserDataDir -Name $save
    $configPaths = @()
    for ($n = 1; $n -le $instanceCount; $n++) {
        $entries = @(Get-AutoProp -Object @($Scenario.slots)[$n - 1] -Name 'config' -Default @())
        $entries = @(Resolve-AutoConfigEntry -Entry @($entries | ForEach-Object { [string]$_ }) -SavePath $savePath)
        $entries = @(Add-AutoAutosaveTag -Entry $entries -SlotNumber $n -SlotCount $instanceCount)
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
        if ($nativeOff) { Write-Info '[DRY-RUN] pliki natywne mf3_dev poza katalogiem gry na czas scenariusza (native off)' }
        for ($n = 1; $n -le $instanceCount; $n++) {
            $dryUri = (Get-AutoModId) + "::/mf3_auto_s$n.lua"
            Write-Info "[DRY-RUN] slot ${n}: TransportFever3.exe --script `"$dryUri`" (MF3_CONFIG=$($configPaths[$n - 1]))"
        }
        return [pscustomobject]@{ Id = $id; Title = [string]$Scenario.title; Verdict = 'DRYRUN'; Result = @(); Dir = $dir; Metrics = $metrics }
    }

    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $suspended = $null
    if ($nativeOff) {
        $suspended = Suspend-AutoNativeFile -Ctx $Ctx -ParkDir (Join-Path $Ctx.Layout.DevDir 'native_off')
        if (@($suspended.Unmanaged).Count -gt 0) {
            $hint = "pliki natywne spoza mf3_dev w katalogu gry: $(@($suspended.Unmanaged) -join ', ') (zainstaluj przez mf3_dev albo usuń ręcznie)"
            Write-Warn "  POMINIĘTY: $hint"
            return [pscustomobject]@{ Id = $id; Title = "$([string]$Scenario.title) [pominięty, $hint]"; Verdict = 'SKIP'; Result = @(); Dir = $dir; Metrics = $metrics }
        }
        $baseText = 'no'
        if ($chosen.Base) { $baseText = 'yes' }
        $modeText = "native=off`r`nparked=$(@($suspended.Parked).Count)`r`nsave=$save`r`nbase_save=$baseText`r`n"
        Write-Mf3Text -Ctx $Ctx -Path (Join-Path $dir 'mode.txt') -Text $modeText
    }
    Invoke-CleanLogsCommand -Ctx $Ctx | Out-Null
    $protectGlob = @(Get-AutoProp -Object $Scenario -Name 'protectSaves' -Default @() | ForEach-Object { [string]$_ })
    $protected = @()
    if ($protectGlob.Count -gt 0) {
        $backupDir = Join-Path $dir 'protected_saves'
        $protected = @(Protect-AutoPlayerSave -UserDataDir $Ctx.UserDataDir -Glob $protectGlob -BackupDir $backupDir)
        Write-Info "  chronione pliki gracza ($($protectGlob -join ', ')): $($protected.Count), kopia w $backupDir"
    }
    $startTime = Get-Date
    $instances = @()
    $wait = $null
    try {
        for ($n = 1; $n -le $instanceCount; $n++) {
            if ($n -gt 1 -and $Opt.DelaySeconds -gt 0) { Start-Sleep -Seconds $Opt.DelaySeconds }
            $uri = (Get-AutoModId) + "::/mf3_auto_s$n.lua"
            $slotEnv = Get-AutoSlotEnv -Scenario $Scenario -SlotNumber $n -Save $save -Save2 ([string](Get-AutoProp -Object $Opt -Name 'Save2' -Default ''))
            if ($slotEnv.Count -gt 0) {
                $envText = (@($slotEnv.Keys | Sort-Object) | ForEach-Object { '{0}={1}' -f $_, $slotEnv[$_] }) -join ' '
                Write-Info "  slot ${n}: env $envText"
            }
            $proc = Start-AutoInstance -ExePath $Ctx.Layout.ExePath -WorkDir $Ctx.GameDir -ConfigPath $configPaths[$n - 1] -ScriptUri $uri -ExtraEnv $slotEnv
            $instances += [pscustomobject]@{ Slot = $n; Process = $proc }
            Write-Info "  slot ${n}: PID $($proc.Id), --script $uri"
        }
        $pids = @{}
        foreach ($instance in $instances) { $pids["$($instance.Slot)"] = $instance.Process.Id }

        $clickPlan = @()
        foreach ($instance in $instances) {
            $slotSpec = @($Scenario.slots)[$instance.Slot - 1]
            foreach ($entry in @(Get-AutoProp -Object $slotSpec -Name 'clicks' -Default @())) {
                $clickPlan += New-AutoClickPlan -Entry $entry -Slot $instance.Slot -ProcessId $instance.Process.Id
                Write-Info "  slot $($instance.Slot): kliknięcia w okno po '$([string](Get-AutoProp -Object $entry -Name 'after' -Default '.'))'"
            }
        }
        $wait = Wait-AutoRun -Instances $instances -Ctx $Ctx -TimeoutSec $timeout -StallSec $stall -DumpDir $dir `
            -MakeDump (-not $Opt.NoDump) -FullDump $Opt.FullDump -ClickPlan $clickPlan
    } finally {
        if ($null -ne $suspended -and @($suspended.Parked).Count -gt 0) {
            $nativeBack = Resume-AutoNativeFile -Ctx $Ctx -Parked $suspended.Parked
            Write-Info "  pliki natywne z powrotem w katalogu gry: $nativeBack z $(@($suspended.Parked).Count)"
        }
        if ($protected.Count -gt 0) {
            $back = Restore-AutoPlayerSave -Kept $protected
            if ($back -gt 0) { Write-Warn "  przywrócono $back skasowanych plików gracza z kopii (rotacja autozapisów gry?)" }
            else { Write-Info '  pliki gracza nietknięte' }
        }
    }
    Write-Info "  koniec: $($wait.Reason) po $($wait.ElapsedSec) s"

    # po zamknięciu gry: logi do folderu wyników i ocena
    $copied = Copy-AutoLogTo -Ctx $Ctx -Dir (Join-Path $dir 'logs')
    $capturedLines = @(Get-AutoProp -Object $wait -Name 'CapturedLines' -Default @())
    if ($capturedLines.Count -gt 0) { Write-AutoCapturedLine -Ctx $Ctx -Dir $dir -Line $capturedLines }
    $logs = Read-AutoLogSet -Ctx $Ctx -CapturedLine $capturedLines
    # zdarzenia z końcowych plików + zebrane w trakcie gry (wspólny stdout.txt gubi linie)
    $events = @(Get-AutoDriverEvent -Logs $logs -Captured @(Get-AutoProp -Object $wait -Name 'MarkerEvents' -Default @()))
    $driverText = @($events | ForEach-Object { $_.Raw })
    Write-Mf3Text -Ctx $Ctx -Path (Join-Path $dir 'driver.txt') -Text (($driverText -join "`r`n") + "`r`n")
    $discover = @($events | Where-Object { $_.Ev -like 'DISCOVER*' } | ForEach-Object { $_.Raw })
    if ($discover.Count -gt 0) {
        Write-Mf3Text -Ctx $Ctx -Path (Join-Path $dir 'discover.txt') -Text (($discover -join "`r`n") + "`r`n")
    }
    $crashReport = Get-AutoCrashReport -Ctx $Ctx -Since $startTime -OtherGameRunning ([bool](Test-AutoOtherGameRunning))
    $crash = @($crashReport.Crash)

    $result = @()
    $result += @(Get-AutoImplicitResult -Events $events -Wait $wait -Instances $instanceCount -NewCrashFile $crash -UnattributedCrashFile @($crashReport.Unattributed))
    foreach ($check in @(Get-AutoProp -Object $Scenario -Name 'checks' -Default @())) {
        $result += Test-AutoCheck -Check $check -Logs $logs -Pids $pids -Events $events -ExitCodes $wait.ExitCodes -Instances $instanceCount `
            -Dirs @{ UserData = $Ctx.UserDataDir; Mf3 = $Ctx.Layout.Mf3Dir } -Since $startTime
    }
    $verdict = Get-AutoVerdict -Result $result
    $report = Format-AutoReport -Scenario $Scenario -Result $result -Wait $wait -Verdict $verdict -Save $save `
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
        checks = @($result | ForEach-Object { [ordered]@{ id = $_.Id; status = $_.Status; count = $_.Count; evidence = $_.Evidence; evidenceLines = @(Get-AutoProp -Object $_ -Name 'EvidenceLines' -Default @()) } })
    }
    Write-Mf3Text -Ctx $Ctx -Path (Join-Path $dir 'result.json') -Text (($json | ConvertTo-Json -Depth 6) + "`r`n")

    foreach ($item in $result) {
        if ($item.Status -in 'FAIL', 'WARN') { Write-Info ("  {0,-4} {1}: {2}" -f $item.Status, $item.Id, $item.Title) }
    }
    Write-Info "  werdykt $id : $verdict  (raport: $(Join-Path $dir 'report.md'))"
    return [pscustomobject]@{ Id = $id; Title = [string]$Scenario.title; Verdict = $verdict; Result = $result; Dir = $dir; Metrics = $metrics }
}

# ----------------------------------------------------------------------------------------------
# run
# ----------------------------------------------------------------------------------------------

# Result comment for a pull request (English: the repository is public). Lists the verdict of every
# scenario and the checks that did not pass, not the full tables (those stay in report.md).
function Get-AutoGitHead {
    try {
        $head = (& git -C (Get-AutoRoot) rev-parse --short HEAD 2>$null | Out-String).Trim()
        if ($head -match '^[0-9a-f]{7,40}$') { return $head }
    } catch { Write-Verbose "git not available: $($_.Exception.Message)" }
    return 'unknown'
}

# A scenario that ended with an exception (not with a verdict from its checks): one FAIL row with the
# message and the position, written to error.txt in the run folder of the scenario.
function New-AutoErrorOutcome {
    param($Scenario, $ErrorRecord, [string]$RunDir)
    $id = [string]$Scenario.id
    $message = [string]$ErrorRecord.Exception.Message
    $where = ''
    if ($null -ne $ErrorRecord.InvocationInfo) { $where = ([string]$ErrorRecord.InvocationInfo.PositionMessage).Trim() }
    $stack = [string]$ErrorRecord.ScriptStackTrace
    $dir = Join-Path $RunDir $id
    try {
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        $text = "$message`r`n`r`n$where`r`n`r`n$stack`r`n"
        [System.IO.File]::WriteAllText((Join-Path $dir 'error.txt'), $text, (New-Object System.Text.UTF8Encoding($false)))
    } catch { Write-Verbose "error.txt not written: $($_.Exception.Message)" }
    $evidence = $message
    if ($stack) { $evidence = "$message | " + (($stack -split "`r?`n" | Select-Object -First 3) -join ' < ') }
    $row = [pscustomobject]@{ Id = 'runner'; Title = 'the scenario ended with an exception'; Status = 'FAIL'; Count = 0; Evidence = $evidence }
    return [pscustomobject]@{ Id = $id; Title = [string]$Scenario.title; Verdict = 'FAIL'; Result = @($row); Dir = $dir }
}

function Format-AutoComment {
    param($Outcome, [string]$Save, [string]$Source, [string]$Head)
    $lines = @('## In-game test automation result', '')
    $lines += "- scripts and mods from commit: ``$Head``"
    $lines += "- DLL source: $Source"
    $saveText = '(last used save)'
    if ($Save) { $saveText = $Save }
    $lines += "- save: $saveText"
    $lines += ''
    $lines += '| Scenario | Verdict | Description |'
    $lines += '| :--- | :--- | :--- |'
    foreach ($item in @($Outcome)) { $lines += "| $($item.Id) | $($item.Verdict) | $(ConvertTo-AutoTableCell -Text $item.Title) |" }
    foreach ($item in @($Outcome)) {
        $rows = @(@(Get-AutoProp -Object $item -Name 'Result' -Default @()) | Where-Object { $_.Status -in 'FAIL', 'WARN' })
        $total = @(Get-AutoProp -Object $item -Name 'Result' -Default @()).Count
        if ($total -eq 0) { continue }
        $lines += ''
        $lines += "### $($item.Id): $($total - $rows.Count) of $total checks passed or informational"
        if ($rows.Count -gt 0) {
            $lines += ''
            $lines += '| Check | Status | Description | Evidence |'
            $lines += '| :--- | :--- | :--- | :--- |'
            foreach ($row in $rows) {
                $lines += "| $($row.Id) | $($row.Status) | $(ConvertTo-AutoTableCell -Text $row.Title) | $(ConvertTo-AutoTableCell -Text $row.Evidence) |"
            }
        }
    }
    $lines += ''
    $lines += '_Posted by tools/mf3_auto.ps1 (-Comment)._'
    $text = ($lines -join "`n")
    if ($text.Length -gt 60000) { $text = $text.Substring(0, 60000) + "`n`n_(truncated)_" }
    return $text
}

function Send-AutoPrComment {
    param([string]$Repo, [int]$Number, [string]$Body)
    $file = [System.IO.Path]::GetTempFileName()
    try {
        [System.IO.File]::WriteAllText($file, $Body, (New-Object System.Text.UTF8Encoding($false)))
        Invoke-Gh -Arguments @('pr', 'comment', "$Number", '-R', $Repo, '--body-file', $file) | Out-Null
        Write-Info "Komentarz z wynikiem dodany do PR #$Number."
    } catch {
        Write-Warn "nie udało się dodać komentarza do PR #${Number}: $($_.Exception.Message)"
    } finally {
        Remove-Item -LiteralPath $file -Force -ErrorAction SilentlyContinue
    }
}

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
    $quickRun = [bool](Get-AutoProp -Object $Opt -Name 'Quick' -Default $false) -or (@($Opt.Scenario) -contains 'quick')
    if ($quickRun) {
        $profiled = @()
        foreach ($item in $selected) {
            if (Test-AutoQuickProfile -Scenario $item) {
                $profiled += Get-AutoQuickScenario -Scenario $item
            } else {
                Write-Warn "  $($item.id): brak profilu quick, scenariusz idzie bez zmian"
                $profiled += $item
            }
        }
        $selected = $profiled
    }
    $planSec = 0
    foreach ($item in $selected) {
        $estimate = Get-AutoEstimateSec -Scenario $item
        $planSec += $estimate
        Write-Info ('  plan: {0,-18} {1}' -f $item.id, (Format-AutoMinute -Seconds $estimate))
    }
    Write-Info ("Szacunek czasu planu: $(Format-AutoMinute -Seconds $planSec) (z uruchomieniem gry i wczytaniem zapisu, bez zapasu na awarie)")
    $budgetMin = [int](Get-AutoProp -Object $Opt -Name 'BudgetMin' -Default 0)
    if ($budgetMin -gt 0 -and $planSec -gt ($budgetMin * 60)) {
        throw "Plan szacowany na $(Format-AutoMinute -Seconds $planSec) przekracza budżet $budgetMin min (-BudgetMin). Wybierz mniej scenariuszy albo profil -Quick."
    }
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
            try {
                $returned = @(Invoke-AutoScenario -Scenario $scenario -Ctx $ctx -Opt $Opt -RunDir $runDir -Template $template)
                $outcomes += @($returned | Where-Object { $null -ne $_ -and $null -ne $_.PSObject.Properties['Verdict'] })
            } catch {
                # an exception must not end the run silently: it becomes a FAIL with the message, so the
                # report and the PR comment say what happened (the other scenarios still run)
                Write-Warn "scenariusz $($scenario.id) przerwany wyjątkiem: $($_.Exception.Message)"
                $outcomes += New-AutoErrorOutcome -Scenario $scenario -ErrorRecord $_ -RunDir $runDir
            }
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
            $source = 'already installed'
            if ($Opt.Pr -gt 0) { $source = "CI artifact of PR #$($Opt.Pr)" }
            elseif ($Opt.CiRun -gt 0) { $source = "CI run $($Opt.CiRun)" }
            elseif ($Opt.From) { $source = "folder or zip $($Opt.From)" }
            $commentText = Format-AutoComment -Outcome $outcomes -Save $Opt.Save -Source $source -Head (Get-AutoGitHead)
            $v1Text = Invoke-AutoV1Report -Outcome $outcomes -RunDir $runDir
            if ($v1Text) { $commentText = $commentText + "`n`n" + $v1Text }
            Write-Mf3Text -Ctx $ctx -Path (Join-Path $runDir 'comment.md') -Text ($commentText + "`r`n")
            if ($Opt.Comment) {
                $target = [int]$Opt.CommentPr
                if ($target -le 0) { $target = [int]$Opt.Pr }
                if ($target -gt 0) {
                    Send-AutoPrComment -Repo $Opt.Repo -Number $target -Body $commentText
                } else {
                    Write-Warn '-Comment wymaga -Pr albo -CommentPr (numer PR); komentarz zapisany w comment.md.'
                }
            }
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
