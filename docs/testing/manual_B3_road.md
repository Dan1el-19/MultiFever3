# B3: budowa drogi odtworzona u drugiego gracza (test ręczny)

Budowy (typ 52, `WorldBuildProposal`, PR 33) nie da się oskryptować: wymaga kliknięcia narzędzia budowy. Test robi Daniel; reszta (start, sesja, logi) idzie przez `tools/mf3_auto.ps1` / `tools/mf3_dev.ps1`. Stan 2026-12-05: **niesprawdzone w grze** (B_session, B_desync i B_resync przeszły, B3 nie było klikane). Kontekst: `docs/CMD_CODEC.md` (typ 52), `docs/DECISIONS.md` D-54, `docs/testing/AUTOMATION.md` §2.

## Przygotowanie

1. Kopia zapisu testowego `MF3_TEST_B` z **włączonymi** modami `mf3_bridge_1` i `mf3_resync_1` (mody włącza w zapisie gracz; skrypt instaluje je z drzewa repo). Obie instancje wczytują tę samą kopię. Bez modów Lua budowa nie ma jak być przechwycona.
2. Build: `-Pr <nr>` / `-From <artefakt>` albo to, co już zainstalowane (`docs/testing/AUTOMATION.md` §2, `docs/MF3_DEV.md`). Lokalny build llvm-mingw, nie artefakt MSVC z CI, jeśli tak testowano wcześniej.
3. Start dwóch instancji z sesją (host + join) i `sync_intercept=1`, `lua_bridge=1`, `resync_provider=1`, `reseed=1` w `config.txt` per instancja. Najprostsza droga: scenariusz `B_session` (`.\tools\mf3_auto.ps1 run B_session -Save "MF3_TEST_B"`) lub `.\tools\mf3_dev.ps1 start -Instances 2` (dokładne klucze: `tools/auto/scenarios/B_session.json`, `docs/MF3_DEV.md`). Uwaga: scenariusz `B_session` sam kończy się po ok. 2 minutach od sesji; na czas B3 trzeba grę trzymać dłużej (start bez scenariusza przez `mf3_dev.ps1` albo scenariusz z dłuższym czekaniem). Nie wymyślać flag, których nie ma w dokumentach.
4. Okna hosta i joina rozsunąć na ekranie. Poczekać, aż w `bridge.log` obu instancji pojawi się `sync: ...` ze stanem `Running` i `lua bridge status` (sesja ruszyła; po starcie obie gry są na 1x).

## Co kliknąć

1. W grze **hosta** wybrać narzędzie budowy dróg i postawić jeden krótki odcinek zwykłej drogi na wolnym terenie (potwierdzić budowę). Jeden odcinek, bez mostów, tuneli i terenu (teren, farba i pędzel poza v1: D-55).
2. Odczekać ok. 5-10 s (opóźnienie wejścia komend ok. 0,4 s, plus ticki sieci).
3. Sprawdzić u **joina** (okno drugiej instancji), czy ten sam odcinek drogi istnieje w tym samym miejscu.
4. Powtórzyć odwrotnie: odcinek z joina, sprawdzić u hosta.
5. Wyjść z obu gier **bez zapisu**.

## Czego szukać w logach

Logi: `%APPDATA%\Transport Fever 3\mf3\` (`bridge.log`, `commands_<pid>.log` osobno dla każdego procesu, D-52; `bridge.log` wspólny, wiersze rozróżnia `pid=`) i `mf3_dev.ps1 collect` (rozdziela po `pid-<PID>\`).

- `bridge.log` hosta, **pomyślny** przebieg: brak linii `sync: command suppressed and not sent: ... type=52` oraz brak `MF3BRIDGE build capture encode error (...)`.
- `bridge.log` hosta, **porażka kodera**: `sync: command suppressed and not sent: encode_failed type=52` (budowa nie jest wysłana; czy narzędzie budowy da się odblokować Esc: [HIPOTEZA], nie sprawdzone).
- `bridge.log` joina, odtworzenie: brak `sync: lua replay FAILED job=... type=52` i brak `MF3BRIDGE replay failed job=...`; w podsumowaniu `lua bridge status: ... ok=<n> fail=0 timeout=0` wartość `ok` rośnie po budowie, `fail` i `timeout` zostają 0 (dla joina; staged/enqueued u hosta). Brak osobnej linii "odtworzono" przy sukcesie: sukces widać w `ok=` i w świecie.
- `commands.log` (oba pidy): po wyjściu z gry linia `counts ...` i `count caller=0x... type=52 n=<n>` potwierdza, że `Add` widział typ 52 (u hosta przy budowie lokalnej; u joina także przy odtworzeniu, jeśli odtworzenie przechodzi przez `Add`: **[HIPOTEZA]**, nie sprawdzone).
- `stdout.txt` (lub `logs/stdout_captured.txt` z `mf3_auto`): `MF3BRIDGE build preview for <narzędzie> took ...` oznacza, że przechwyt podglądu budowy działa; `MF3BRIDGE build capture encode error (...)` to błąd kodera po stronie Lua.
- Brak linii `DESYNC` ani `resync` po budowie (rozjazd po budowie = FAIL, nawet jeśli droga jest widoczna).

## Kryteria

- **PASS**: odcinek drogi postawiony u jednego gracza pojawia się u drugiego w tym samym miejscu, w obie strony; `lua bridge status` bez `fail`/`timeout`; brak `encode_failed type=52`, `lua replay FAILED`, `DESYNC`; obie gry bez zawieszenia i bez nowych plików w `crash_dump\` (poza fałszywym wpisem drugiej instancji, `STATUS.md` §5).
- **FAIL**: droga nie pojawia się u drugiego gracza; `encode_failed type=52`; `lua replay FAILED` / `MF3BRIDGE replay failed`; `DESYNC` po budowie; zawieszenie narzędzia budowy lub gry (zapisać ostatnie 30 linii `bridge.log` z godziną).
- **Wynik częściowy** (opisać, nie zgadywać): droga jest, ale w innym miejscu / z innym kosztem / dopiero po resyncu.

## Po teście

1. `.\tools\mf3_dev.ps1 collect -OutDir C:\Users\Daniel\mf3_re\wyniki -Label B3` (przed kolejnym startem gry: `stdout.txt` jest nadpisywany).
2. `.\tools\mf3_dev.ps1 restore` (przywraca DLL, mody i `config.txt`).
3. Wynik wpisać do `docs/testing/README.md` (tabela stanu, wiersz B3) i `docs/STATUS.md` §4; surowe logi zostają lokalnie.
