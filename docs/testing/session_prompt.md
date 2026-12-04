> Prompt do wklejenia lokalnemu agentowi. Plan, priorytety i stan testów: `README.md` w tym folderze. Przeniesiony z plików projektu 2026-12-01 bez zmian merytorycznych; poprawiono tylko ścieżki do modów sond (teraz `docs/testing/mods/`). Uwaga: numery runu CI i commita w części I §0 mogą być nieaktualne: zamiast `gh run download` użyj `tools/mf3_dev.ps1 install -Pr 14` (`docs/MF3_DEV.md`), a numer PR/gałęzi sprawdź w `docs/STATUS.md`. Mod `mf3_ui_probe` jest tylko lokalnie u Daniela (nie ma go w repo), `mf3_spike_b` (kopia `mf3_spike` z innym `modId`) też.

# Wspólny prompt dla lokalnego agenta: wszystkie testy w grze (wersja 2, 1.12 23:45)

Na main jest `tools/mf3_dev.ps1` (instrukcja: `docs/MF3_DEV.md`). Używaj go do instalacji, configu, zbierania logów i przywracania. Uwaga: w grze jest już wgrany STARY artefakt PR 14 i mod `mf3_ui_probe` (backup w `C:\Users\Daniel\mf3_re\sync_stage_a\backup_orig\`). Część II statyczną (mody) i III A/B (UI) poprzedni agent już zrobił, a ich wyniki są w `C:\Users\Daniel\mf3_re\`.

Kolejność:
1. **Bez gry, sam:** I §0 (podmiana na NOWY artefakt PR 14), IV część bez gry (resolver os.* na kopii exe, Ghidra `getLocalTime`), III dodatek do części C (odczyt plików gry).
2. **Gra, Daniel gra, a Ty prowadzisz:** I próba A, III część C (panel UI), II sonda listy modów z wczytanego zapisu, IV test w grze (osobny build PR 19, osobne uruchomienie), I próby B i C (dwie instancje) + `mf3_logdiff`.
3. Na końcu `mf3_dev.ps1 restore`, jeden raport z sekcjami I–IV, wyniki zapisz tam, gdzie każdy prompt każe.
Jeśli coś się wywróci, zapisz wynik i przejdź do następnego niezależnego kroku. Nie zgaduj. Jeśli Daniel ma mało czasu: priorytet I.A → III.C → I.B.

---
# I. Zszycie (PR 14)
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

Uwaga (nowszy build): pliki mają numer sesji w procesie, `flight_<pid>_s<N>.mf3l` / `.txt` (N = 1, 2, ...), zob. `docs/SYNC_DESIGN.md` §11.7; w poleceniach niżej podstaw `_s1`.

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

---
# II. Mody i DLC
# Prompt dla lokalnego agenta: fakty o modach i DLC do `mod_set_sha256` v2

Repo: Dan1el-19/MultiFever3, `docs/MOD_SET.md` (sekcja 4, „Nieustalone"). Gra: `C:\GOG Games\Transport Fever 3`, build 40444. Innych instalacji (F:\) nie ruszaj. Zasady jak w poprzednich promptach: czytaj tylko, nic nie zapisuj w grze, gra zawsze zamykana BEZ zapisu, pracuj na KOPII zapisu. Zrób sumy SHA-256 `settings.lua`, `profile.lua`, `settings_keys_v3.lua` przed i po. Nie zgaduj: czego nie ustalisz, zapisz „nie ustalono" z opisem, co sprawdziłeś. Oznaczaj [GRA] (zaobserwowane), [STAT] (Ghidra/pliki), [HIPOTEZA].

Surowe dane trzymaj w `C:\Users\Daniel\mf3_re\modset\`. Nie wklejaj do raportu całych plików: struktura (nazwy kluczy, typy, 1-2 przykładowe wartości).

## 1. Gdzie jest lista aktywnych modów i jej kolejność (najważniejsze)
1. `%APPDATA%\Transport Fever 3\`: wypisz wszystkie pliki i podkatalogi (nazwa, rozmiar, data). Który plik trzyma wybór modów gracza? Przeszukaj `settings.lua`, `profile.lua` i inne pliki tekstowe pod kątem fraz `mod`, `dlc`, `order`, `active`, `enabled` (nazwy kluczy + ich zawartość strukturalnie).
2. Czy w grze (menu Mody / mod manager) da się ustawić **kolejność** modów (priorytet, przeciąganie, numer)? Zrób zrzut ekranu menu. Jeśli kolejności nie ma: sprawdź, czy gra ładuje mody w kolejności alfabetycznej/po `modId`/po `severity`, i na jakiej podstawie to stwierdzasz.
3. Test na kopii zapisu, bez zapisu na końcu: włącz 2 mody użytkownika (np. skopiuj `mf3_spike` jako `mf3_spike_b` z innym `modId` w `mod.json`), zapamiętaj stan plików z pkt 1, zmień kolejność/włączenie w grze, wyjdź. Co się zmieniło na dysku (pliki, klucze)?
4. Czy **zapis gry** zawiera listę użytych modów i ich kolejność (nagłówek/metadane `.sav`)? Czy gra przy wczytaniu zapisu z modem, którego nie masz, coś pokazuje (komunikat, lista)? Tylko obserwacja na kopii.
5. W logu startowym (`stdout.txt`) szukaj wierszy o ładowaniu modów (`UpdateBaseFileSystemMods`, `ModHubMod`, `Mods`, `Loading`). Czy gdziekolwiek w logu jest **uporządkowana** lista aktywnych modów (z pozycją)? Wiemy, że kolejność wierszy `new ModHubMod was installed` wygląda na losową (hash), więc potwierdź, czy się zmienia między uruchomieniami.
6. [STAT] Ghidra, tylko odczyt: gdzie gra buduje wektor `std::vector<ModId>` przekazywany do `UpdateBaseFileSystemMods` i skąd go bierze (`UserProfile::RefreshMods`, `CMenuUI::RefreshMods`). Czy kolejność tego wektora zależy od ustawień gracza? Podaj nazwy funkcji i RVA, bez zgadywania.

## 2. Co znaczy „aktywny" i DLC
1. Które mody są „aktywne" w danej sesji: wbudowane (`mods\release\*`) zawsze? `UserMods` tylko po włączeniu? Jak wygląda wpis o włączeniu (z pkt 1.1)?
2. DLC: `dlcs\urbangames_deluxe_upgrade_pack`, `dlcs\urbangames_preorder_pack`. Czy gra traktuje je jako aktywne samą obecnością folderu, czy przez własność w GOG Galaxy (`GetDlcMods`)? [STAT] co robi `GalaxyUserProfileBackend::GetDlcMods` i co zwraca, gdy Galaxy jest wyłączone (log: „mod.io backend for Galaxy is disabled"). Czy da się wyłączyć DLC w grze (ustawienie)? Nie usuwaj ani nie zmieniaj folderów gry.
3. Czy gracz bez danego DLC (folder nieobecny) może wczytać zapis, który użył jego zawartości? Jeśli nie da się tego sprawdzić bez zmiany plików gry, napisz „nie ustalono" (nie przenoś folderów).

## 3. Format pakietu i co liczyć do skrótu
1. Pełna struktura `mod.json` dla: 2 wbudowanych modów, obu DLC i `mf3_spike` (klucze i wartości, bez treści skryptów). Czy są pola zależności, wersji, parametrów, `severity*` (ich znaczenie z `api\tealdef\api\type\mod.d.tl` i `modhub.d.tl`: streść pola, nie cytuj całych plików)?
2. `_content.json` (DLC ma 749 KB): schemat (klucze, typy, 3 przykładowe wpisy). Czy zawiera ścieżki, rozmiary, skróty plików (jaki algorytm)? Czy jest w każdym pakiecie, także w modach użytkownika? Kto go generuje (gra przy instalacji/cookingu)?
3. `texture_metadata_cache.lua` i inne pliki generowane lokalnie: które pliki w pakiecie mogą się różnić między dwiema identycznymi instalacjami (cache, znaczniki czasu)? Podaj listę nazw plików/wzorców w pakietach wbudowanych i DLC, które wyglądają na generowane.
4. **Parametry modów** (`allModParams`): czy mody w TF3 mają parametry ustawiane przez gracza (`params` w `mod.lua`/`mod.json`)? Gdzie gra je zapisuje (zapis gry, `settings.lua`) i w jakim formacie? Jeśli żaden mod w instalacji ich nie ma, napisz to i wskaż, gdzie szukałeś.
5. `revision` w `mod.json` a przyrostek `_N` w id systemu plików gry (`urbangames_tycoon_1`): czy `N` = `revision`? Dlaczego część wbudowanych (`urbangames_campaign`, `urbangames_campaign_mission_0x`) nie ma przyrostka?

## 4. Skan skryptów (opcjonalnie, na końcu)
Po scaleniu PR z tym promptem zbuduj `mf3_mod_scan` (CMake, cel `mf3_mod_scan`, działa też na Windows) i uruchom: `mf3_mod_scan "C:\GOG Games\Transport Fever 3\mods" "%APPDATA%\Transport Fever 3\mods"`. Wklej do raportu liczbę plików i listę ostrzeżeń `MF3-S00x` (to także test skanera na prawdziwych modach). Jeśli PR jeszcze nie scalony, pomiń.

## 5. Raport
Jedna wiadomość do Daniela, po polsku, krótko, w kolejności: (1) skąd brać listę i kolejność modów (plik/klucz albo „nie ustalono") i czy zapis gry je niesie; (2) co znaczy „aktywny" dla modu i DLC; (3) co liczyć z pakietu (pliki stabilne vs generowane); (4) parametry modów; (5) `revision` vs `_N`. Wyniki zapisz w `docs/re_notes/modset_40444.md` na osobnej gałęzi i otwórz PR do `main` (bez zmiany kodu).

---

# Dopisek (2026-12-01): sonda listy aktywnych modów z wczytanego zapisu (następna wspólna sesja testów)

Kontekst: część statyczna (raport `modset_40444_static.md`) ustaliła, że źródłem prawdy dla sesji jest lista aktywnych modów wczytanego zapisu (`GameModDesc` + `modParams`), a gra loguje ją jako blok `+ Active mods:` przy wczytaniu. Kolektor w `game_bridge` (PR 21) przyjmuje tę listę jako argument; brakuje sposobu, by ją odczytać w działającej grze (`docs/MOD_SET.md`, N1). Te same zasady co wyżej: tylko odczyt, KOPIA zapisu, wyjście BEZ zapisu, nie zgadywać, [GRA]/[STAT]/[HIPOTEZA]. Robimy to w jednej sesji z testem `sync/` i III C (UI), bez dodatkowych uruchomień gry, jeśli się da.

## A. Co jest „listą sesji" (w grze)
1. Okno wczytywania zapisu pozwala zmienić listę modów (było „wyłącz `mf3_spike` w opcjach zapisu"). Czy lista użyta w sesji to (a) lista z zapisu, (b) lista z zapisu po zmianach gracza w tym oknie, czy (c) coś jeszcze (np. `activeModsState`)? Sprawdź: wczytaj tę samą kopię zapisu dwa razy, raz bez zmian i raz z wyłączonym/dodanym modem; porównaj blok `+ Active mods:` w `stdout.txt`.
2. Dla każdego z wczytań zapisz: pełny blok `+ Active mods:` (kolejność, format wiersza, czy są DLC `urbangames_*_pack`, `modSource`, parametry) oraz godzinę. Wklej do raportu dosłownie (to kilka–kilkanaście wierszy).
3. Czy kolejność w bloku zmienia się po przestawieniu modów w opcjach zapisu przed wczytaniem (test z `mf3_spike` i `mf3_spike_b` z `C:\Users\Daniel\mf3_re\modset\`; wrzuć `mf3_spike_b` do `%APPDATA%\Transport Fever 3\mods\` dopiero w tej sesji)?
4. Czy blok jest w `stdout.txt` od razu (flush) i czy `mf3_bridge` mógłby go przechwycić: [STAT] funkcja logująca `0x32dc30`: sygnatura, skąd bierze listę (adres struktury/wektora), na którym wątku biegnie.

## B. Gdzie ta lista leży w pamięci po wczytaniu (Ghidra, tylko odczyt)
1. Obiekt (nazwa klasy z RTTI, RVA getterów/globali), który trzyma wektor `GameModDesc` aktywnej sesji i mapę `modParams`. Czy da się je znaleźć po nazwie klasy RTTI lub stringu asercji, bez offsetów twardo wpisanych (zasada `symbol_resolver`)?
2. Układ `GameModDesc` (offsety i typy: `modId`, `modSource`, `modhubModId`, `name`, `severityRemove`; MSVC `std::string` = 32 B), rozmiar elementu, układ wektora (begin/end). Bez zgadywania: podaj, z których instrukcji to wynika.
3. Układ `modParams` (typ kontenera, klucz = `modId`, wartość = ?). Czy da się z tego zrobić stabilne bajty (te same u wszystkich graczy z równym `save_sha256`), bez adresów wskaźników.

## C. Alternatywa: parsowanie `.sav` (tylko jeśli B jest zbyt trudne)
1. Rozpakuj zstd kopię zapisu, potwierdź offset i układ wektora `GameModDesc` (`0x5d`) dla 3 różnych zapisów (różne zestawy modów) i porównaj wynik parsowania z blokiem `+ Active mods:` z A. Zgodność? Zapisy `Sonda*.sav` z `C:\Users\Daniel\mf3_re\` wystarczą.
2. Wskaż offset i format zserializowanej mapy `modParams` (np. ~692256 w `Sonda.sav`) i czy jej długość można wyznaczyć bez parsowania reszty zapisu.
3. Przy tym podejściu pamiętaj o A.1: jeśli lista sesji ≠ lista w zapisie (gracz zmienił ją w oknie wczytywania), samo `.sav` nie wystarczy.

## D. Raport (dopisek)
Po polsku, krótko: (1) co jest listą sesji (A.1); (2) dosłowny blok `+ Active mods:` z dwóch wczytań; (3) rekomendacja: przechwyt logu, odczyt pamięci czy parsowanie `.sav`, z uzasadnieniem i listą rzeczy `nie ustalono`. Wyniki dopisz do `docs/re_notes/modset_40444.md` (ta sama gałąź i PR co reszta, bez zmiany kodu).

---
# III. UI
# Prompt dla lokalnego agenta: próbka UI (ModEntryPointExtension) w TF3

Repo: Dan1el-19/MultiFever3, build gry 40444. Gra: `C:\GOG Games\Transport Fever 3`; innych instalacji nie ruszaj. Nie zmieniasz plików gry. Wszystko ma być read-only poza modem w `%APPDATA%\Transport Fever 3\mods\mf3_ui_probe\` (mod jest nasz). Wyniki: `C:\Users\Daniel\mf3_re\ui_probe\`.

Cel: sprawdzić w grze, że nasz panel React pokazuje statyczny tekst i reaguje na przycisk, oraz ustalić, jak UI może rozmawiać z mf3_bridge. Wiemy tylko (docs/spike_40444.md §4.1, [GRA]): stan GUI ma osobny Lua z własnym `api.cmd`; mod wchodzi do niego zasobem `*.res.lua` z `type = "react-replacement-config"` (działa, patrz `spike/` v4). Wtyczki UI to [STAT/HIPOTEZA]: zasób `type = "react-plugin ::<punkt rozszerzenia>"`, `RegisterPluginRecipe`, `ModEntryPoint.ModEntryPointExtension : ExtensionPoint0`. Składni ani sygnatur nie znamy, więc nie zgaduj: bierzesz je z plików gry.

## A. Fakty z plików gry (tylko odczyt, bez kopiowania kodu)
1. `Select-String -Recurse` po `C:\GOG Games\Transport Fever 3\base` i `api` (`*.tl`, `*.d.tl`, `*.lua`) dla: `ModEntryPointExtension`, `ExtensionPoint0`, `RegisterPluginRecipe`, `react-plugin`, `react-replacement-config`, `ReplaceRecipe`, `CallOriginalRecipe`, `RegisterWrapperRecipe`.
2. Do `ui_discovery.md` zapisz: ścieżki plików z trafieniami, pełne deklaracje typów z `*.d.tl` (sygnatury, to nie jest kod), a z przykładów w `base/` tylko sam kształt użycia (nazwy pól, kolejność argumentów), maks. kilkanaście linii na przykład. Odpowiedz na pytania:
   - jaki dokładnie `type` ma zasób wtyczki i co jest w `data` (jak podajemy komponent: ścieżka pliku, nazwa funkcji?);
   - w jakim języku jest komponent (Teal/Lua zwracający drzewo React? jakie funkcje/elementy dostępne: tekst, przycisk, panel, pozycjonowanie, `useState`/hooki?);
   - gdzie leży punkt `ModEntryPointExtension` w widoku gry (stały róg ekranu, pasek?) i czy wtyczki są też w menu głównym, czy tylko w grze;
   - jak komponent odczytuje stan gry (hook/selektor) i jak wysyła komendę lub zdarzenie (`api.cmd.sendCommand`, `makeScriptingSendEventCmd`, `api.gui.fireGuiScriptEvent`).
3. Jeśli któregoś nie da się ustalić z plików: napisz "nie ustalono" i co sprawdziłeś. Wtedy przerwij i odeślij samo A (nie buduj B na zgadywaniu).

## B. Mod `mf3_ui_probe` (Teal lub Lua, jak wymaga gra)
Na bazie `docs/testing/mods/mf3_spike` (jego `mod.json`/`modinfo.json`, osobne `modId`, np. `mf3_ui_probe_1`). Zawartość:
1. Wtyczka na `ModEntryPointExtension` z panelem: stały tekst `MF3 UI probe OK` i jeden przycisk `Ping`. Składnia dokładnie wg A.
2. Po kliknięciu `Ping` (każdy punkt osobno, błąd jednego nie blokuje reszty, wszystko w `pcall`, wynik do `print` z tagiem `MF3UI`):
   a. licznik kliknięć w stanie komponentu, widoczny w panelu (dowód reakcji);
   b. `makeScriptingSendEventCmd` z `id="mf3_ui"`, `name="ping"`, `param={n=<licznik>}` przez `api.cmd.sendCommand` (kierunek UI -> silnik; wiadomo, że dociera do `handleEvent` w silniku);
   c. `api.gui.fireGuiScriptEvent` (jeśli jest w A) z tym samym id/name, żeby sprawdzić, czy `guiHandleEvent` w game script go widzi;
   d. `app.saveUserdata` z kluczem `mf3_ui_ping` i wartością licznika, oraz `app.getAllUserdata`/`loadUserdata` odczyt (kanał plikowy; kierunek bridge -> UI to hipoteza, do sprawdzenia w C).
3. Game script (`*.gs.lua` jak w `docs/testing/mods/mf3_spike`): w `handleEvent` (silnik) i `guiHandleEvent` loguj `MF3UI` + src/id/name/param oraz `updateCount`, żeby było widać, który wątek odebrał zdarzenie.

## C. Test w grze
1. Zbuduj i wgraj bridge z `main` (jak w poprzednich promptach), `%APPDATA%\Transport Fever 3\mf3\config.txt`: `log_scripts=1`. Włącz mod w MODS, wczytaj ZAPIS TESTOWY (kopia), wejdź do gry (nie tylko menu).
2. Zrób zrzut ekranu z widocznym panelem (jeśli panelu nie ma: zrzut, co jest zamiast, i linie `ERROR` z `stdout.txt`).
3. Kliknij `Ping` 3 razy. Zapisz: czy licznik w panelu rośnie; linie `MF3UI` ze `stdout.txt`.
4. Z `mf3\commands.log`: czy jest komenda typu 27 (scripting event) z naszym `id`/`name`/payloadem, i w którym kliknięciu (to dowód, że UI -> bridge przechodzi przez hook `Add`).
5. Gdzie fizycznie wylądował `saveUserdata` (ścieżka pliku na dysku, format) i czy plik podrzucony tam z zewnątrz (ręcznie, nowa wartość klucza `mf3_ui_inbox`) jest widoczny przez `loadUserdata` bez restartu gry.
6. Czy panel jest też w menu głównym (przed wczytaniem zapisu): tak/nie.
7. Przy awarii lub błędzie moda: ostatnie 30 linii `stdout.txt`, `bridge.log` i godzina.

## Odeślij
`ui_discovery.md`, `stdout.txt` (tylko linie `MF3UI` i `ERROR`), fragment `commands.log` z p. 4, zrzut ekranu, odpowiedzi na p. 5-6, kod moda `mf3_ui_probe` (żebym wrzucił go do `mod/` po potwierdzeniu).

## III. Dodatek do części C
# Dodatek do części C próbki UI (do uruchomienia razem z testem w grze)

Źródło pytań: docs/UI_DESIGN.md §6 (gałąź `claude/project-thread-ncls7c`). Odpowiedzi do ui_discovery.md (odczyt plików gry, bez gry) i do wyników C (w grze).

## Bez uruchamiania gry (odczyt `gui/` w katalogu gry, tak jak w części A)
1. Pole tekstowe: czy w `gui/` jest komponent wprowadzania tekstu (np. `TextInput`/`InputField`/`EditBox`, szukaj w `gui/**` i `game_react_globals`)? Podaj jego sygnaturę i przykład użycia (kształt, nie kod). Potrzebne: IP, port, nazwa gracza.
2. Ponowne otwarcie okna: jak inne mody/okna gry otwierają singleton po zamknięciu (przycisk na pasku, skrót klawiszowy, zdarzenie)? Czy `addSingletonWindow` da się wywołać z reakcji na zdarzenie (np. `guiHandleEvent` albo hook klawisza)? Czy w `game.tl` są inne niewidoczne/widoczne punkty rozszerzeń poza `ModEntryPointExtension` (np. w pasku bocznym albo menu gry po ESC)?
3. Rozmiar i pozycja `builtin.Window`: czy da się ustawić pozycję/rozmiar/zwinięcie, czy okno jest zawsze modalne/przesuwalne?

## W grze (część C)
4. Czy okno otwiera się samo po wejściu do gry (po wczytaniu zapisu) i czy po zamknięciu można je otworzyć ponownie? Jak?
5. Czy `app.saveUserdata` z poziomu stanu GUI zapisuje plik, gdzie i w jakim formacie, i czy plik zmieniony z zewnątrz jest widoczny przez `loadUserdata` bez restartu gry.

---
# IV. Czas w Lua (PR 19)
# Prompt dla lokalnego agenta: deterministyczne os.* (test resolvera na exe, test w grze, getLocalTime)

Repo: Dan1el-19/MultiFever3, gałąź `claude/project-thread-rnqozp` (PR do main; numer w wątku). Gra: `C:\GOG Games\Transport Fever 3`, build 40444. Innych instalacji nie ruszaj. W grze pracuj na KOPII zapisu. Opis tego, co robi kod: `docs/re_notes/lua_os_time_40444.md`. Nie zgaduj: czego nie da się ustalić, zapisz jako "nie ustalono" z opisem, co sprawdziłeś.

## A. Resolver na prawdziwym exe (bez uruchamiania gry)
1. Zbuduj z gałęzi `mf3_resolve_check` (preset `windows-msvc` albo `windows-mingw`, cel `mf3_resolve_check`).
2. Uruchom na KOPII `TransportFever3.exe`: `mf3_resolve_check.exe "<kopia>\TransportFever3.exe"`. Wklej całe wyjście.
3. Szukam linii `os time: ...` i `site rva=...`. Oczekiwane wartości z analizy statycznej (RVA): `os.clock` 0x304f940, `os.time` 0x304fd40, `os.date` 0x304f980, `os.getenv` 0x304f800, local calendar (`ThreadSafeLocalTime`) 0x308e4a0. Jeśli jest `os time failed at: <krok>`: wklej krok i opisz w Ghidrze (tylko odczyt, na kopii), czego w tej funkcji brakuje względem opisu w `lua_os_time_40444.md` §3.
4. Dla każdego `site rva` (clock, _time64 w os.time, _mktime64, _time64 w os.date, strftime, _localtime64, getenv wrapper) podaj z Ghidry: bajty instrukcji (ma być `FF 15 ..` albo dla getenv `E8 ..`) i 2-3 instrukcje przed i po. Odpowiedz na pytania:
   - clock: czy po wywołaniu kod czyta `eax`/`rax` jako wynik (np. `cvtsi2sd`)?
   - _time64 (oba): czy `rcx` to `0`, czy wskaźnik na zmienną lokalną?
   - _mktime64: czy `rcx` to wskaźnik na `struct tm` (9 intów, 36 B) w ramce, i czy kod po wywołaniu porównuje `rax` z -1 i odświeża tabelę z `tm`?
   - strftime: czy `r8` to format (jaka długość: jedna konwersja `%X`, czy cały format)?
   - _localtime64: skąd `rcx` (wskaźnik na `time_t`), co `ThreadSafeLocalTime` robi z wynikiem (kopia do bufora wołającego?).
   - getenv wrapper: sygnatura (argument w `rcx`: `const char*`?), typ wyniku w `rax` (`const char*` lub NULL?) i jak wynik trafia do `lua_pushstring`.

## B. Test w grze (po A; jeśli A pokazuje błąd, przerwij i opisz)
1. Zbuduj `mf3_bridge.dll` z gałęzi, wgraj jak dotąd (version.dll proxy + mf3_bridge.dll).
2. Zainstaluj mod-sondę `os_time/mf3_ostime` (folder `docs/testing/mods/mf3_ostime` w repo, `mod.json` bezpośrednio w `mods\mf3_ostime\`) i włącz w grze.
3. `%APPDATA%\Transport Fever 3\mf3\config.txt`:
   ```
   log_scripts=1
   reseed=1
   ```
4. Uruchom grę, wczytaj zapis testowy, 2-3 minuty na normalnej prędkości, 30 s w pauzie, zamknij.
5. Zbierz i wklej:
   - z `mf3\bridge.log`: linie `os time ACTIVE` albo `os time DISABLED`, `reseed ACTIVE` albo `reseed DISABLED` (jeśli DISABLED: tylko to i koniec),
   - z `mf3\commands.log`: ostatnią linię `ostime clock=... failed=...` i `reseed callbacks=...`,
   - z `stdout.txt`: co najmniej 30 linii `MF3OSTIME` (`gs_update` i `gs_guiUpdate`).
6. Kryteria (sprawdź i napisz tak/nie z przykładową linią):
   - `time` = 1704067200 + podłoga(`updateCount` / 20); `clock` = `updateCount` * 0.05 (s).
   - `time` = `time2` i `clock` = `clock2` w tym samym wywołaniu (prawdziwy zegar by rósł).
   - W pauzie `updateCount`, `time` i `clock` stoją.
   - `utc` zgodne z `time`; `local` identyczne z `utc`; `zone` = `UTC|+0000`; `star_t` zgodne z `utc`.
   - `table`: `os.time{year=2024,month=1,day=32,hour=12}` = 1706788800 i `norm=2024-2-1 wday=5 yday=32` (Lua: niedziela=1, czwartek=5, yday liczone od 1).
   - `getenv_PATH` i `getenv_USERNAME` = `nil`.
   - `getLocalTime`: wartość z prawdziwego zegara (zapisz, czy zmienia się między liniami). To NIE jest objęte hookami.
   - Counters: `ostime ... failed=0`, `clock/time/mktime/zone/local/getenv` > 0, `outside` > 0 jest OK (to wywołania spoza callbacków).
   - Poza callbackiem (konsola gry: `print(os.time(), os.clock(), os.getenv("PATH"))`) wartości zegarowe, nie z gry.
   - Gra się nie wywróciła, UI działa (menu, nowa gra, wczytanie, animacje, podwójne kliknięcie).
7. Jeśli gra się wywróciła: ostatnie 30 linii `bridge.log` i `commands.log` i czas awarii. Podejrzane w pierwszej kolejności: `getenv` (wynik `0` z wrappera) i `strftime` (podmieniony format).
8. Dwie instancje (jeśli się da): ten sam zapis, `reseed=1` w obu, mod-sonda w obu, logi per `pid`. Dla tego samego `updateCount` wartości `time`, `clock`, `utc`, `table` identyczne w obu `stdout.txt`.

## C. `api.util.getLocalTime` (Ghidra, tylko odczyt, na kopii)
Skrypt `game_mechanics/game_time/game_time.script.tl:193` (tryb `timeOfDayMode == "Local"`) woła `os.date("*t", api.util.getLocalTime())` i wysyła `makeGameSetTimeOfDayCmd`. Ustal:
1. Sygnatura w tealdef (`api/tealdef`, grep `getLocalTime`): typ zwracany, jednostka (sekundy, ms?).
2. Adres funkcji C i skąd bierze czas: import CRT (`_time64`, `_localtime64`, `_mktime64`), `GetLocalTime`/`GetSystemTime`/`GetSystemTimeAsFileTime`, `std::chrono` (`QueryPerformanceCounter`, `system_clock`)? Podaj import i adres wywołania (RVA), czy przez IAT.
3. Czy zwraca czas lokalny (strefa, DST) czy UTC.
4. Które skrypty gry go używają (grep po `base/` i `dlcs/`, `.lua`/`.tl`, także w `.zip`): w logice symulacji czy tylko w GUI.
5. Czy `game_time.script.tl` w trybie `Local` działa w skrypcie symulacji (`update`), czy w GUI (`guiUpdate`), i skąd bierze `timeOfDayMode` (ustawienie zapisu/gry czy lokalne).
Wynik zapisz w `docs/re_notes/lua_os_time_40444.md` (nowy §6) z oznaczeniem [STAT]/[GRA].
