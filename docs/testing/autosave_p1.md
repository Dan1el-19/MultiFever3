# Test w grze: autozapis P1 (D-84)

Dla jednej sesji testowej, po merge (albo na gałęzi PR). Kod i testy na atrapach przechodzą; w grze **nic z tego nie było uruchomione**. Projekt: `docs/AUTOSAVE_DESIGN.md` §6. Zasady ogólne: `docs/testing/README.md` §1 (kopia zapisu, wyjście bez zapisu, `mf3_dev.ps1 restore`).

## Konfiguracja (obie instancje)

`config.txt` hosta i klienta (dwie instancje, `MF3_CONFIG` per instancja): `sync=host` / `sync=join`, `sync_intercept=1`, `lua_bridge=1`, `resync_provider=1`, `reseed=1`, **`autosave=1`**, `autosave_interval_min=1` (zapis co ok. minutę gry; połowa tej wartości to minimalny odstęp zamówień). W grze włączyć autozapis co 1 minutę (opcja gracza). Wyniki w `bridge.log` obu instancji.

## Kryteria

| # | Co | PASS | Jeśli FAIL |
| :--- | :--- | :--- | :--- |
| 1 | start sesji | `bridge.log` obu: `synchronised autosave ON`; brak `autosave=1 needs` | brakuje `sync_intercept` albo `resync_provider` w configu |
| 2 | autozapis hosta | w obu `bridge.log`: `autosave saved ... slot=1 ... tick=N` z **tym samym `tick` i `seq`**; w katalogu zapisów obu instancji `mf3_autosave_1.sav` | zapisać linię `autosave skipped/FAILED/TIMED OUT` z `reason`; `begin_failed` = kanał zajęty albo Lua nie odpowiada (`resync lua status`) |
| 3 | gra po zapisie | gra nie wisi, UI zapisu wraca do normy, kolejny autozapis idzie (`slot=2`, potem `slot=1`); w pauzie bez zmian `skipped reason=no_changes` | **najważniejsze ryzyko**: odroczona i porzucona komenda `GameSave` psuje stan autozapisu gry; opisać objaw (okno "zapisuje", brak kolejnych zamówień) |
| 4 | własny autozapis klienta | `autosave skipped reason=client_request`, plik klienta powstaje z zamówienia hosta | |
| 5 | czas i sesja | `took_ms` zapisu obu; sesja `Running`, bez `Halted`, bez timeoutu bezczynności (podniesiony do 60 s) | zapisać `took_ms` i kto się rozłączył |
| 6 | sumy | brak `DESYNC` w ciągu 10 minut po 2-3 zapisach | rozjazd po zapisie = hipoteza o `TerrainTileBrush` fałszywa; zapisać `lane` |
| 7 | zapis ręczny | zapis ręczny gracza i szybki zapis działają lokalnie (`passed_local` rośnie, plik gracza powstaje) | |

Znane ograniczenie: dopóki gra nie jest krokowana pod tick (STATUS §4.2 pkt 2), "ten sam tick" znaczy ten sam tick sieci, a nie ten sam `updateCount`; zapisy obu peerów mogą się różnić stanem o kilka kroków gry.

## Wynik w grze 2026-12-05: FAIL

Dwie instancje na jednym PC, poprawki z gałęzi `fix` na `d064b6d`. Kryterium 1 PASS; 2 częściowo (ten sam `tick` i `seq`, ale wspólny plik i błąd `Rename filesystem_error` mimo `autosave saved`); 3 FAIL (brak kolejnego zamówienia, potem awaria obu gier); 5 i 6 bez uwag dla pierwszego zapisu; 4 zaobserwowane raz; 7 niesprawdzone. Szczegóły: [`wyniki_2026-12-05.md`](wyniki_2026-12-05.md) §3.2.

## Update 2026-12-05 (D-93): two instances on one PC

- `tools/mf3_auto.ps1` sets `autosave_tag=slot<N>` for every slot that has `autosave=1` when a scenario runs two or more instances; for a manual run set `autosave_tag=hostpc` and `autosave_tag=joinpc` in the two config files. The files are then `mf3_autosave_<tag>_<slot>.sav`. Without a tag the two games share their files and the save fails.
- Criterion 2 (file): look for `mf3_autosave_<tag>_1.sav` of each instance. `autosave saved` now means the file was found; a missing, empty or stale file gives `autosave FAILED` and a line `the game reported the save done but the file is ...: <path>`.
- Criterion 3 (next order): `bridge.log` prints `autosave status: game_requests=N saves_started=M last_request_ago=S` every 30 s. PASS needs `game_requests` of the host's game to grow past 1 after the first save; `autosave WARNING: the game has not requested an autosave` means the dropped `GameSave` command probably left the game's autosave busy (`docs/AUTOSAVE_DESIGN.md` section 7 lists the fallbacks).
- Before the test move the player's own `autosave_*` files away: the game's rotation deletes older ones.

