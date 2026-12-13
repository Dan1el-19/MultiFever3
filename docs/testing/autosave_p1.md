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


## Update 2026-12-06 (D-103): release of the game's command, own timer

Result of the previous run (`90f268b`, comment on PR 37): first synchronised autosave PASS on both instances; the host's game did not order a second one (`game_requests=1` for about 6 minutes); criterion 3 FAIL.

Change under test: the game's own `GameSave` command is released after every synchronised save instead of dropped, and the host orders saves from its own timer when the game is silent for 1.5 intervals (`docs/AUTOSAVE_DESIGN.md` section 8).

Run `B_autosave` (or the manual equivalent) with `autosave_interval_min=1`, game autosave option 1 min, for **at least 8 minutes** (3 or more consecutive autosaves). Expected in `bridge.log`:

| # | Check | PASS | If FAIL |
| :--- | :--- | :--- | :--- |
| 3a | consecutive autosaves | `autosave saved` with `slot=1`, `slot=2`, `slot=1` (three or more, same `seq` and `tick` on both peers) | note which slot is missing and the last `autosave status:` line |
| 3b | the game keeps ordering | host `autosave status: game_requests` grows by about 1 per minute; `game_saves_released` grows with it; no `autosave WARNING` | if `game_requests` stays at 1 but `timer_orders` grows, the release did not unblock the game and the own timer carries the saves; report both numbers |
| 3c | indicator | the autosave indicator disappears after each save in both games (observe) | report when it stays |
| 3d | native save after ours | the game's own `autosave_*` file appears after each synchronised save on the host; no `FAILED`, no `DESYNC`, no crash, session `Running` | a crash or `DESYNC` right after a save points at the second save; report the log lines before it |
| 3e | duration | note the freeze of one cycle (`took_ms` of ours plus the visible freeze of the native save) | |
| 7 | manual and quick save | manual save and quick save work locally during the session; they do not reset or block the next autosave | |

Also check `deferred_discarded` in `autosave status:` stays 0 (the game's command is no longer discarded). Move the player's `autosave_*` files away first: the game's rotation deletes older ones.

## Update 2026-12-07 (D-104): the release crashed the host, drop plus host timer is the default

Result at `f1db7ae` (comment on PR 69): the first synchronised autosave worked on both peers, then the host asserted `IsCurrentlySaving()` right after the game's native autosave of the released command (3a, 3b, 3d FAIL). Release is now opt-in (`autosave_release_game_save=1`, do not use for this test). Default: the game's command is dropped and the host's own timer orders every further save, one interval after the last one.

Run `B_autosave` again with `autosave_interval_min=1`, game autosave option 1 min, for at least 8 minutes. The scenario now expects:

| # | Check | PASS | If FAIL |
| :--- | :--- | :--- | :--- |
| 1 | start | `synchronised autosave ON ... game command dropped, own timer 60 s` on both | wrong config or an old build |
| 3a | consecutive saves | `autosave saved` with `slot=1`, `slot=2`, `slot=1` (three or more) on **both** peers, same `seq` and `tick` | note the last `autosave status:` line and any `FAILED` / `TIMED OUT` |
| 3b | timer carries the cadence | host `autosave status:` shows `timer_orders` growing about once per minute and `game_saves_dropped=1`, `game_saves_released=0`; the game's own `game_requests` stays at 1 (expected) | if `timer_orders` stays 0, report `game_requests`, `last_request_ago` and the lines around the first save |
| 3c | game state | note whether the autosave indicator stays visible after the first save (expected: it does); no assertion, no crash dialog | a crash dialog: keep the minidump and the last lines of `bridge.log` |
| 3d | files | `mf3_autosave_slot1_*.sav` and `mf3_autosave_slot2_*.sav` are rewritten each cycle (file time); the game writes no own `autosave_*` file | |
| 3e | duration | `took_ms` per cycle on both peers | |
| 7 | manual and quick save | a manual save and a quick save during the session work and do not block the next timer save | report what the game does (indicator, error) |

`deferred_discarded` in `autosave status:` grows by one per request (the dropped command). `autosave WARNING` does not appear in this mode.

## Result 2026-12-09 at `8bfc645` (D-104): PASS

Comment on PR 69, [GRA]: `B_autosave`, about 10 minutes, `autosave_interval_min=1`, two instances on one PC. Automation 23 PASS, 0 FAIL, 0 WARN, cross-checked in `bridge.log`.

- 3a: 9 saves on both peers, slots 1,2,1,2,..., identical `seq` 1-9 and `tick` 287 + 300 n.
- 3b: host `timer_orders` 0 to 8, one per minute; `game_saves_dropped=1`, `game_saves_released=0`, `game_requests=1`, `deferred_discarded=1`; no `autosave WARNING`.
- 3c: the indicator stayed visible on the host after the first save (checked for about 3 minutes only); no assertion, crash dialog or minidump.
- 3d: slot files rewritten each cycle; the game wrote no own `autosave_*` file.
- 3e: `took_ms` 797-953 on both peers.
- 7: manual save and quick save (F10) work; the next timer save came on schedule.
- No `DESYNC`, no `FAILED` / `TIMED OUT`.

Observations: opening the in-game menu on the host stops only the host's game updates (local pause, not synchronised), so `drift` grows (-9 to -82). The join's game requested its own autosave only after the host quit; [HYPOTHESIS] host-ordered saves keep restarting the join game's autosave timer. Open: indicator behaviour over a longer session, and a session longer than 10 minutes with a large save.

**2026-12-13 (D-160, not run in the game; replaces the experiment of D-155, removed):** for the joiner's autosave dialog that stayed open on a large save, both peers' `config.txt` take `autosave=1` and `game_autosave_hook=1` (`docs/AUTOSAVE_DESIGN.md` section 10). Expected: `game_autosave_hook ACTIVE: UI::CGameUI::AutoSave rva=...` on both peers, no "Autosave..." dialog on either peer, synchronised saves at the game's own interval with `game_autosaves_taken=` growing in `sync status`, no `IsCurrentlySaving()` assertion. A session that cannot resolve the target is refused (`game_autosave_hook: <step>`). Do not combine with `autosave_release_game_save=1`.
