# MF3_DEV: skrypt `tools/mf3_dev.ps1`

Skrypt PowerShell (Windows PowerShell 5.1 i PowerShell 7) do testów w grze: instaluje i zdejmuje `version.dll` + `mf3_bridge.dll`, ustawia `config.txt`, czyści i zbiera logi, instaluje mody testowe i startuje 1 lub 2 instancje gry. Zastępuje ręczne kopiowanie z promptów dla lokalnego agenta.

```powershell
cd <repo>
.\tools\mf3_dev.ps1 help
```

Jeśli polityka wykonywania blokuje skrypt: `powershell -ExecutionPolicy Bypass -File .\tools\mf3_dev.ps1 <polecenie> ...`.

Automatyczne scenariusze (start do zapisu bez klikania, PASS/FAIL, 2 instancje) działają na tym narzędziu: `tools/mf3_auto.ps1`, opis w `docs/testing/AUTOMATION.md`.

## Zasady bezpieczeństwa

- `-GameDir` (domyślnie `C:\GOG Games\Transport Fever 3`) musi zawierać `TransportFever3.exe`, inaczej skrypt odmawia. Dotyka tylko: `version.dll` i `mf3_bridge.dll` w `-GameDir`, `mf3\`, `mods\<nazwa moda>` i `crash_dump\stdout.txt` w `-UserDataDir` (domyślnie `%APPDATA%\Transport Fever 3`) oraz plików wskazanych jawnie (`-File`, `-OutDir`). Innych instalacji (np. `F:\`) nie ruszaj: nie podawaj ich w `-GameDir`.
- `install` i `restore` odmawiają, gdy gra działa (DLL są zablokowane).
- Kopie zapasowe i stan: `%APPDATA%\Transport Fever 3\mf3\dev\` (`state.json`, `backup\`). Pierwsza kopia oryginału jest nietykalna: kolejne `install` jej nie nadpisują, więc `restore` zawsze wraca do stanu sprzed pierwszej instalacji.
- `restore` najpierw sprawdza wszystko (kopie, SHA-256), dopiero potem zmienia pliki. Plik zmieniony po instalacji (SHA inny niż zapisany) wstrzymuje przywracanie, dopóki nie podasz `-Force`.
- `-DryRun` przy każdym poleceniu: tylko wypisuje, co by zrobiło. (Źródło `-Pr`/`-Run` jest w tym trybie nadal pobierane do katalogu tymczasowego.)

## Polecenia

### install

```powershell
.\tools\mf3_dev.ps1 install -Pr 14                       # artefakt CI mf3-windows-x64 najnowszego runu głowy PR
.\tools\mf3_dev.ps1 install -Run 123456789               # konkretny run CI
.\tools\mf3_dev.ps1 install -From C:\build\artifact      # folder (szuka version.dll i mf3_bridge.dll rekurencyjnie)
.\tools\mf3_dev.ps1 install -From C:\Downloads\mf3-windows-x64.zip
.\tools\mf3_dev.ps1 install -Pr 14 -Mod .\docs\testing\mods\mf3_spike,.\docs\testing\mods\mf3_ostime
.\tools\mf3_dev.ps1 install -Mod .\docs\testing\mods\mf3_ostime   # sam mod
```

`-Pr` i `-Run` wymagają `gh` (GitHub CLI) z `gh auth login`; `-Repo` zmienia repozytorium (domyślnie `Dan1el-19/MultiFever3`). Dla `-Pr` brany jest najnowszy run głowy PR, który ma jeszcze niewygasły artefakt (także gdy inny job CI padł). Każdy plik: kopia oryginału (jeśli istniał), kopiowanie, weryfikacja SHA-256. Ponowna instalacja tego samego pliku nic nie zmienia. Mod to folder z `mod.json` w korzeniu; trafia do `mods\<nazwa folderu>`, istniejący mod o tej nazwie jest zachowany w kopii. Nazwa folderu nie musi mieć sufiksu `_1`: id moda w grze to `modId` z `mod.json` (np. folder `mf3_bridge` z `modId=mf3_bridge_1` ładuje się jako `mf3_bridge_1::`; wiki TF3, D-79). A mod may carry `mf3_include.json` (`{ "include": [ { "from": "../mf3_codec", "to": "content/mf3_codec" } ] }`): `install` then installs a working copy with the listed folders added (`from` relative to the mod folder, `to` relative to the mod root, no `..`), the manifest itself is not copied to the game and the repo folder stays untouched. `mod/mf3_bridge` uses this to get `mod/mf3_codec` on every `install -Mod .\mod\mf3_bridge` (also together with `-Pr`/`-Run`/`-From`); run it from a full repo checkout, otherwise the install stops with a message naming the missing folder. Sama instalacja moda go nie włącza: trzeba go włączyć w zapisie (MODS w grze).

### config

```powershell
.\tools\mf3_dev.ps1 config -Preset loopback
.\tools\mf3_dev.ps1 config -Preset host -Set sync_intercept=1,sync_port=27151
.\tools\mf3_dev.ps1 config -Set log_commands=1,log_scripts=1
.\tools\mf3_dev.ps1 config -Preset host -File C:\Users\Daniel\mf3_re\host.txt   # tylko plik, bez ruszania mf3\config.txt
```

Presety: `off` (pusty plik, wszystko wyłączone), `log` (`log_commands=1`, `log_scripts=1`), `reseed` (`log_commands=1`, `log_scripts=1`, `reseed=1`), `loopback`, `host`, `join` (`sync=...`). `-Set` dopisuje lub nadpisuje klucze. Znane klucze: `log_commands`, `log_scripts`, `reseed`, `sync`, `sync_address`, `sync_port`, `sync_intercept`, `sync_steps_per_tick`, `sync_input_delay`, `lua_bridge`, `resync_provider`, `resync_debug`, `probe_alloc`, `probe_gametime`, `sync_verify`, `sync_save`, `sync_mods`, `world_sums`, `unpause_to_start` (nieznany klucz: ostrzeżenie, mostek go zignoruje). Plik jest zapisywany bez BOM (BOM zepsułby pierwszy klucz), limit 4096 bajtów. Bez `-File` zmienia się `mf3\config.txt`, a oryginał jest zachowany do `restore`.

### clean-logs, collect

```powershell
.\tools\mf3_dev.ps1 clean-logs
.\tools\mf3_dev.ps1 collect -OutDir C:\Users\Daniel\mf3_re\sync_stage_a -Label proba_B
```

`clean-logs` usuwa `mf3\*.log`, `mf3\*.log.*` (rotacja `commands_<pid>.log.1`; od D-52 `commands_<pid>.log` osobno dla każdego procesu, wcześniej jeden `commands.log`) i `crash_dump\stdout.txt` (nie rusza `config.txt`). `collect` tworzy folder `<OutDir>\<rrrrMMdd-GGmmss>[-etykieta]` (domyślnie `mf3\dev\collected\`) z: `mf3\` (logi, `config.txt`, pliki `instance*.txt`), `stdout.txt`, `manifest.txt` (SHA-256 exe i DLL, źródło instalacji, PID-y działającej gry) oraz `pid-<PID>\<log>`: te same logi rozdzielone po `pid=` z każdej linii (linie bez `pid=` trafiają do poprzedniego pid). Przy dwóch instancjach `stdout.txt` jest jeden (wspólny `%APPDATA%`), nadpisuje go ostatnio wystartowana gra: dla dwóch instancji polegaj na logach mostka.

### restore

```powershell
.\tools\mf3_dev.ps1 restore
.\tools\mf3_dev.ps1 restore -Force     # także pliki zmienione po instalacji
```

Przywraca oryginalne DLL (albo usuwa te, których nie było), mody i `config.txt`, weryfikuje SHA-256, usuwa stan i kopie. Bez zapisanego stanu: nic nie robi. Przerwany `restore` można powtórzyć (każdy krok jest zapisywany).

### start

```powershell
.\tools\mf3_dev.ps1 start                                 # 1 instancja, mf3\config.txt
.\tools\mf3_dev.ps1 start -Preset1 loopback               # 1 instancja z własnym configiem (MF3_CONFIG)
.\tools\mf3_dev.ps1 start -Instances 2                    # host (sync=host) + po -DelaySeconds (5) join (sync=join)
.\tools\mf3_dev.ps1 start -Instances 2 -SyncIntercept     # oba z sync_intercept=1
.\tools\mf3_dev.ps1 start -Slot 2                         # tylko druga instancja (np. po wczytaniu zapisu w hoście)
.\tools\mf3_dev.ps1 start -Instances 2 -Config1 .\host.txt -Config2 .\join.txt
```

Konfiguracje instancji powstają w `mf3\dev\instance1.txt` i `instance2.txt` i trafiają do gry przez zmienną `MF3_CONFIG` ustawianą tylko w procesie danej instancji (wymaga mostka z obsługą `MF3_CONFIG`, PR 14). Instancja bez własnego configu czyta `mf3\config.txt`. Kolejność prób: host wczytuje zapis, potem druga instancja wczytuje TEN SAM zapis; z gry zawsze wychodzi się bez zapisu.

### status

Pokazuje SHA-256 DLL w katalogu gry i czy zgadzają się ze stanem po instalacji, zainstalowane mody i źródło.

## Typowy przebieg

```powershell
.\tools\mf3_dev.ps1 install -Pr 14 -Mod .\docs\testing\mods\mf3_spike
.\tools\mf3_dev.ps1 clean-logs
.\tools\mf3_dev.ps1 config -Preset loopback
.\tools\mf3_dev.ps1 start
# ... test w grze, wyjście bez zapisu ...
.\tools\mf3_dev.ps1 collect -OutDir C:\Users\Daniel\mf3_re\wyniki -Label proba_A
.\tools\mf3_dev.ps1 restore
```

## Testy

`tests/powershell/mf3_dev.Tests.ps1` (Pester 5, fałszywy folder gry i fałszywy `%APPDATA%` w `$TestDrive`, `gh` i start procesu zamockowane). Lokalnie: `Invoke-Pester tests/powershell -Output Detailed`. Analiza: `Invoke-ScriptAnalyzer -Path tools/mf3_dev.ps1 -Settings tools/PSScriptAnalyzerSettings.psd1` (wyniki Error/Warning, wykluczone: `PSAvoidUsingWriteHost` i `PSUseShouldProcessForStateChangingFunctions`, bo narzędzie jest interaktywne i ma własny `-DryRun`). W CI: job `powershell` (Windows, PowerShell 7 i Windows PowerShell 5.1). Skrypt ma BOM UTF-8 (Windows PowerShell 5.1 inaczej czyta polskie znaki jako ANSI): nie zapisuj go bez BOM.
