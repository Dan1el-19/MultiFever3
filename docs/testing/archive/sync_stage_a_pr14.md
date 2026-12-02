> ARCHIWUM (2026-12-01): prompt historyczny, jego treść weszła do `../session_prompt.md` albo test jest już wykonany. Ścieżki typu `spike/`, `os_time/`, `/mnt/project-files/` odnoszą się do dawnych plików projektu; odpowiedniki w repo: `docs/testing/mods/`, `docs/testing/archive/`.

# Prompt dla lokalnego agenta: test wpięcia sync/ w grze, etap A (PR 14)

Repo: Dan1el-19/MultiFever3, PR 14 (gałąź `claude/project-thread-7oxqmo`, `docs/SYNC_DESIGN.md` §11). Gra: `C:\GOG Games\Transport Fever 3`, build 40444. Innych instalacji nie ruszaj. Pracuj na KOPII zapisu, z gry wychodź zawsze BEZ zapisu. Ghidry nie potrzeba.

Zasada: nie zgaduj, nie poprawiaj kodu w trakcie testu. Co nie działa, opisz (z liniami `bridge.log`). To wpięcie jest EKSPERYMENTALNE i nigdy nie było w grze: oczekuj błędów, to jest cel testu.

## 0. Przygotowanie (agent, bez Daniela)
1. Podmień DLL na wersję z zielonego CI PR 14: run `46771374629` (commit `bd8b0cb`, wszystkie joby zielone), artefakt `mf3-windows-x64`. To wersja z zapisem czarnej skrzynki (`flight_<pid>.mf3l`); starszy artefakt (run 46766301510) jej nie ma, nie używaj go. Zamknij grę, zachowaj stare pliki w kopii i podmień:
```
set D=C:\Users\Daniel\mf3_re\sync_stage_a\dll_bd8b0cb
gh run download 46771374629 -R Dan1el-19/MultiFever3 -n mf3-windows-x64 -D %D%
mkdir %D%\stare
copy "C:\GOG Games\Transport Fever 3\version.dll" %D%\stare\
copy "C:\GOG Games\Transport Fever 3\mf3_bridge.dll" %D%\stare\
dir /s /b %D%\*.dll
copy /Y <znaleziony>\version.dll "C:\GOG Games\Transport Fever 3\"
copy /Y <znaleziony>\mf3_bridge.dll "C:\GOG Games\Transport Fever 3\"
```
(`gh run download` może rozpakować pliki w podfolderach: użyj ścieżek z `dir /s /b`. Jeśli `version_chain.dll` leżał obok dotąd, zostaw go.) Sprawdź w pierwszym `bridge.log` linię `mf3_bridge loaded` i potem `sync ACTIVE` (po sync=...). Jeśli `gh` nie ma dostępu, pobierz artefakt ręcznie z zakładki Actions tego runu.
2. Zachowaj stare `%APPDATA%\Transport Fever 3\mf3\config.txt` i `bridge.log`, zacznij od czystego `bridge.log`.
3. Kopia zapisu testowego (ta sama dla wszystkich prób). Mod `mf3_spike` wyłącz, żeby nie zakłócał.
4. Czego szukać w `bridge.log` (każda linia ma `pid=`): `sync ACTIVE`, `sync: UI thread N hooked`, `sync: world found`, `sync: session running, gate=...`, `sync status:` (co 30 s: `intercepted`, `released`, `pending`, `other_thread`, `drift`), `tickmap ...` (co 25 ticków), `sync: STOPPED: ...`, `sync: flight record written (...)` (zapis czarnej skrzynki), `sync WARNING`, `sync DISABLED`.

## 1. Próba A: loopback, jedna instancja (Daniel, ok. 10 min)
`config.txt` dokładnie:
```
sync=loopback
```
(`log_commands` jest wtedy ignorowane, tak ma być.) Start gry, wczytaj kopię zapisu. Agent czeka na `session running, gate=intercept` w `bridge.log`, mówi Danielowi "gotowe", potem kroki (Daniel odpowiada "gotowe", agent zapisuje godzinę):
1. Nic nie klikaj 1 minutę.
2. Zbuduj odcinek drogi (komenda powinna wykonać się z opóźnieniem ok. 0,4 s). Czy narzędzie budowy nie zawisło po kliknięciu?
3. Zburz coś (buldożer).
4. Kup pojazd, utwórz linię, przypisz pojazd.
5. Prędkość: 2x, pauza, 1x (też z opóźnieniem 0,4 s, ale działa).
6. W pauzie postaw odcinek drogi, zostaw pauzę 30 s. Czy komenda wykonała się w pauzie?
7. Kliknij budowę drogi i NATYCHMIAST zmień narzędzie (Esc / inne narzędzie), powtórz 5 razy. Czy gra się nie wywraca, czy narzędzie nie zostaje w oczekiwaniu?
8. Wyjdź BEZ zapisu.

Czarna skrzynka (próba A): w `%APPDATA%\Transport Fever 3\mf3\` powinien powstać `flight_<pid>.mf3l` i `flight_<pid>.txt` (zapis okresowy co ok. minutę gry, przy końcu sesji i, jeśli gra przepuszcza `WM_QUIT`/`WM_CLOSE`, przy zamknięciu). Sprawdź: czy pliki są, jakie mają rozmiary i czas, czy po wyjściu z gry (bez zapisu) czas pliku jest świeży, czy w `bridge.log` są linie `sync: flight record written (periodic|game closing|...)`. Zapisz, KTÓRY z powodów (`periodic` / `game closing` / powód `STOPPED`) pojawił się po wyjściu z gry: to mówi, czy zapis przy zamknięciu działa, czy tylko okresowy. Skopiuj pliki `flight_*` do `C:\Users\Daniel\mf3_re\sync_stage_a\proba_A\`.

Zbierz z `bridge.log`: ostatnie `sync status:` (liczniki `intercepted` / `released` / `pending` / `other_thread` / `dropped`), wszystkie linie `sync WARNING`, `STOPPED`, `command rejected`, `suppressed and not sent`, 10 linii `tickmap` (dryf). `pending` powinno wrócić do 0. `other_thread` > 0 oznacza komendy z innych wątków (zapisz ile i kiedy).

## 2. Próba B: dwie instancje, localhost, sesja cieniowa (Daniel, ok. 10 min)
Obie instancje dzielą `%APPDATA%`, więc każda dostaje własny plik konfiguracji przez zmienną `MF3_CONFIG`. Utwórz dwa pliki:
- `C:\Users\Daniel\mf3_re\sync_stage_a\host.txt`: `sync=host`
- `C:\Users\Daniel\mf3_re\sync_stage_a\join.txt`: `sync=join` (adres i port domyślne: `127.0.0.1:27150`)

Start (z dwóch osobnych konsol `cmd`, z folderu gry):
```
set MF3_CONFIG=C:\Users\Daniel\mf3_re\sync_stage_a\host.txt
TransportFever3.exe
```
```
set MF3_CONFIG=C:\Users\Daniel\mf3_re\sync_stage_a\join.txt
TransportFever3.exe
```
Kolejność: najpierw host, wczytaj w nim kopię zapisu; potem druga instancja, wczytaj TĘ SAMĄ kopię. Join próbuje łączyć co 2 s (do 60 prób) od momentu wczytania świata. Oczekiwane w logu hosta: `host listening on port 27150`, potem `session running, gate=passthrough`; w logu joina to samo. Handshake nie liczy hashy (zera), więc niezgodny zapis NIE zostanie odrzucony: pilnuj, żeby zapis był ten sam.
1. Obie instancje: nic nie klikaj 2 minuty, 1x.
2. W jednej z nich zbuduj drogę, potem pauza w jednej (w sesji cieniowej komendy gracza wykonują się od razu, bez sieci; nic nie powinno się wywrócić).
3. Jeszcze 2 minuty bez akcji. Wyjdź z obu BEZ zapisu.

Po wyjściu z obu instancji uruchom porównanie (Python 3.9+, z klonu repo na gałęzi PR 14 lub `main`):
```
python tools\mf3_logdiff\mf3_logdiff.py "%APPDATA%\Transport Fever 3\mf3\flight_<pidA>.mf3l" "%APPDATA%\Transport Fever 3\mf3\flight_<pidB>.mf3l" "%APPDATA%\Transport Fever 3\mf3\bridge.log"
```
(`<pidA>`, `<pidB>`: `pid=` z `bridge.log`; instancje dzielą katalog, więc są dwa pliki `flight_*`.) Wklej do raportu pierwszą linię `WYNIK: ...` i całą sekcję sum per lane i dryfu; jeśli narzędzie zwróci kod 2 lub 3 (błąd wejścia, INCONCLUSIVE), podaj komunikat i rozmiary plików. Wynik OK lub INCONCLUSIVE jest dopuszczalny: to test narzędzia i zapisu, nie sesji. Pamiętaj: `sim_tick` to dziś liczba zamówionych kroków, więc suma stanu gry jeszcze nie jest prawdziwa (docs/LOGDIFF.md §4). Skopiuj pliki `flight_*` i wynik do `C:\Users\Daniel\mf3_re\sync_stage_a\proba_B\`.

Zbierz z obu logów: czy `session running` w obu; `tickmap` (dryf) w obu: czy dryf rośnie, czy stoi (to kalibracja `steps_per_tick_1x`: ile aktualizacji gry przypada na tick 5 Hz przy 1x, i co dzieje się z dryfem w pauzie); czy jest `DESYNC` albo `STOPPED` (z powodem); `sync status:` obu; CPU i VRAM obu instancji w przybliżeniu.

## 3. Próba C: dwie instancje, przechwyt prędkości (Daniel, ok. 5 min)
Jak w próbie B, ale oba pliki z dodatkową linią `sync_intercept=1`. Po `session running, gate=intercept` w obu:
1. W joinie wciśnij pauzę, potem 2x, potem 1x. Oczekiwane w logach obu instancji: `session sim state: paused=1` i prędkości. Gra NIE zatrzyma się naprawdę (to znany brak, §11.5 pkt 3): zapisz tylko, czy linie są w obu logach i po jakim czasie.
2. W hoście wciśnij pauzę: to samo.
3. W jednej instancji spróbuj zbudować drogę: oczekiwane `command suppressed and not sent: encode_failed type=52`, narzędzie budowy może zostać w oczekiwaniu (opisz, co widzisz; Esc ratuje?). Wyjdź BEZ zapisu.

## 4. Raport
Jedna wiadomość do Daniela, po polsku, krótko: (0) czy `flight_<pid>.mf3l` powstają (A, B, C) i przy jakim powodzie zapisu po wyjściu z gry; (1) A: czy gra grywalna w loopback, czy narzędzia nie wisiały (w tym test zmiany narzędzia), czy `pending` wraca do 0, czy komenda w pauzie się wykonała; (2) B: czy sesja ruszyła w obu, jaki dryf (liczby), `DESYNC`/`STOPPED`, wynik `mf3_logdiff` (WYNIK, pierwszy tick/lane rozbieżności jeśli jest); (3) C: czy prędkość z joina dotarła do hosta i odwrotnie; (4) crashe z ostatnimi 30 liniami `bridge.log`; (5) wszystko, co dziwne. Surowe logi trzymaj w `C:\Users\Daniel\mf3_re\sync_stage_a\`, do wiadomości wklej tylko wycinki. Wyniki zapisz w `docs/re_notes/sync_stage_a_40444.md` na osobnej gałęzi i otwórz PR do `main` (bez zmiany kodu). Przywróć dll i `config.txt` sprzed testu.
