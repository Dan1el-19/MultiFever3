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
