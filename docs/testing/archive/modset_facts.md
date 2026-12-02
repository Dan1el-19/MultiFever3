> ARCHIWUM (2026-12-01): prompt historyczny, jego treść weszła do `../session_prompt.md` albo test jest już wykonany. Ścieżki typu `spike/`, `os_time/`, `/mnt/project-files/` odnoszą się do dawnych plików projektu; odpowiedniki w repo: `docs/testing/mods/`, `docs/testing/archive/`.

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
