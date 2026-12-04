# MPFever a blokery MF3: analiza i propozycje

Stan: 2026-12-04. Źródło: [dkdknight/MPFever](https://github.com/dkdknight/MPFever), HEAD `a9e75db` (0.9.7, 2026-11-24), czytane w całości lokalnie (tylko odczyt). Nasz kod: `main` + gałąź `feat/save-provider-bridge` (`c888dc9`, zawiera PR 19/25/24/26). Znaczniki: **[ICH KOD]** przeczytane u nich, nie uruchomione u nas; **[HIPOTEZA]** mój wniosek; **[GRA]** wymaga testu w grze.

## 0. Licencja i formalności

- MPFever: **GPL-3.0-or-later** dla wersji po 0.4.5 (pełny `LICENSE` GPLv3, `README.md` "GPL-3.0-or-later", `NOTICE.txt`). Wersje do 0.4.5: MIT. Część kodu MPFever pochodzi z TPF3-MP (MIT, Julian Cooper): przy kopiowaniu zachować te noty.
- Nasze repo: GPL-3.0 (`LICENSE`). Kod GPL-3.0-or-later można włączyć do projektu GPL-3.0 (wynik pozostaje GPL-3.0). Obowiązki: zachować noty praw autorskich i oznaczyć zmiany, nagłówek w skopiowanym pliku z autorem i źródłem (plik, commit), wpis w `THIRD_PARTY_LICENSES.txt`.
- **`THIRD_PARTY_LICENSES.txt` nie wymienia MPFever** (są tam tylko SafetyHook, Zydis, Zycore, Catch2, zstd). Nic jeszcze nie zostało skopiowane, więc dziś to nie błąd, ale przy pierwszym skopiowanym fragmencie wpis jest wymagany.
- **Konflikt z naszymi zasadami**: `AGENTS.md` §1 (zakaz kopiowania/parafrazowania MPFever, clean-room), `docs/DECISIONS.md` D-01 i D-53, nagłówek `docs/re_notes/prior_art_mpfever_feverlink.md`. Zgoda Daniela z tego wątku (2026-12-04) ją uchyla dla MPFever; trzeba to zapisać (nowa decyzja, zmiana §1). **FeverLink3 (PolyForm Noncommercial) i SwiftFever zostają zakazane.**
- **Uwaga o D-03 (licencja finalna)**: skopiowanie kodu GPL na stałe wiąże projekt z GPL-3.0 (nie da się później zmienić na własną ani permisywną bez zgody autorów MPFever). Jeśli D-03 ma pozostać otwarte, kopiować tylko to, co się opłaca.
- **AOB**: `AGENTS.md` §2.3 zakazuje twardych adresów i AOB niezależnie od licencji. Sygnatury bajtowe MPFever (`native/mpfever_sigs.txt`, ok. 115 linii, w tym blok dla builda 40444) nadają się jako **mapa "gdzie szukać w Ghidrze"**, z której wyprowadzamy własne kotwice (stringi asercji, RTTI). Nie wklejamy ich do kodu bez zmiany tej reguły.

## 1. Crash gettera komponentu GameTime

**U nas** (`command_log.cpp`, `read_game_time`): `component_getter(engine, entity)`, gdzie `engine` pochodzi z argumentu `GameScriptSystem::Update`, a `entity` z `CGameTime::GameTimeChanged` (`rcx+0x10`). Dwa różne źródła, zapis pamięci wątków, drugie wczytanie świata w jednym procesie = nieaktualny `engine` (potwierdzone testem: `0xc0000005`, stary wskaźnik).

**MPFever [ICH KOD]** (`native/mpfever_native.cpp`: `StepOf` 4132, sygnatury 4792-4793): nigdy nie woła wewnętrznego gettera komponentów. Woła **cienki getter samej gry** `GameTime::updateCount()` (ciało: `mov rax,[rcx+10h]; mov rcx,[rcx+8]; mov edx,[rax]; call getComponent; mov eax,[rax+40h]`; `tickCount` ma `+3Ch`), z argumentem `time = *(gs+0x28)` czytanym z **żywego stanu gry `gs`**, który moduł łapie w pętli symulacji (argument+8 pętli). Przed odczytem `VirtualQuery` sprawdza, czy `gs+0x18` i `time` są czytelne. Engine i encja pochodzą więc z jednego obiektu (`CGameTime`: +8 engine, +0x10 wskaźnik encji), więc nie mogą się rozjechać. Nie używają SEH ani try/catch.

**Hipoteza "encji jeszcze nie ma"**: zgodna z danymi, ale nie jedyna; MPFever robi inaczej, więc nie musi jej rozstrzygać. Gdy trzeba sprawdzić istnienie, mają `EntityExists(engine,id)` i `HasComponent(engine,id,&typeindex)` (resolwowane z asercji `ModuleBuilder.cpp:268`, `ModuleBuilderGuard` 4995) i wołają je przed użyciem.

**Propozycja (lepsza wydajnościowo i bezpieczniejsza)**:
1. Czytać licznik **wewnątrz naszego hooka `GameTimeChanged`** (mamy go: `on_game_time_changed`), z `rcx` = `CGameTime`: `engine = [rcx+8]`, `entity = **(rcx+0x10)`; odczyt przez cienki getter albo bezpośrednio, wynik do `std::atomic<uint64_t>`. Inne wątki (Update, GUI) czytają atomic: zero wywołań gettera na wielu wątkach, zero nieaktualnych wskaźników, koszt = jedna operacja na krok. [HIPOTEZA + GRA: czy `GameTimeChanged` woła się co krok i czy licznik jest już zwiększony w chwili wywołania; nasza notatka ma to jako `[UNVERIFIED IN GAME]`.]
2. Rozwiązać cienki getter jako cel (po kształcie funkcji: ciało z punktu wyżej, dwie sztuki różniące się offsetem `3C`/`40`; kotwica: wywołanie z `GameTimeChanged`/`GameScriptSystem::Update`) zamiast wewnętrznego gettera komponentu.
3. Zachować osłonę SEH tylko jako pas bezpieczeństwa (PR 19), nie jako mechanizm.
4. Reseed przy wczytaniu świata: MPFever wykrywa nowy świat po **zmianie wskaźnika stanu gry w iteracji** i hooku `ReplDetour` (kopia stanu przy wczytaniu, `MaintAtLoad` 6228) = ten "sygnał zwolnienia świata", którego nam brakuje (`docs/re_notes/command_layer_40444.md`).

**Bez gry**: przepisanie na odczyt w hooku (kod + testy jednostkowe dekodera) tak; rozstrzygnięcie "co dokładnie crashuje" nie. Potrzebny wynik z gry: log z `GameTimeChanged` (częstość, wartość licznika vs Lua).

## 2. Zawieszenie wątków po autozapisie przy `sync_intercept=1`

**U nas**: bramka wstrzymuje typ 13 (`GameSave`), którego nie umie zakodować. Gałąź `feat/save-provider-bridge` ma już poprawkę (typ 13 przepuszczany lokalnie), **nietestowana w grze**.

**MPFever [ICH KOD]** (`GameAutosaveGate` 4948, `InstallNoGameAutosave` 5392, `PatchSaveCleanup` 4913, `CHANGELOG` 0.7.7/0.7.8/0.8.17):
- Nie wstrzymuje zapisu w `Add` w ogóle (wstrzymywane są tylko wybrane typy: budowy, zakupy itd.).
- **Wyłącza autozapis gry na czas sesji**: w teście `UI::CGameUI::AutoSave` (po przekroczeniu `autosaveIntervalMinutes`) zeruje licznik czasu, jeśli moduł Lua pisze "puls życia" (`bridge_alive.txt` co 2 s; starszy niż 10 s = sesja nieaktywna, autozapis wraca). Powód: autozapis jednej gry zatrzymywał ją na 2,4-4 s, a w 2 z 4 przypadków pojazdy rozjechały się w minutę.
- Zapis sesji robi **host w pauzie wszystkich gier**, pod własną nazwą (nigdy nie nadpisuje zapisu, w którym się gra), po zakończeniu odtwarzanych budów (do 10 s).
- NOP-uje czyszczenie `TerrainTileBrush` w obsłudze zapisu (zapis zmieniał świat tej gry, która zapisuje).
- Zapis dużego świata = 12-16 s bez odpowiedzi silnika: limity czasu (waity) muszą stać w miejscu na czas zapisu (`G.saveBusy`, max 60 s).

**Decyzja Daniela (2026-12-04): autozapisu NIE wyłączamy** (przy crashach tracie się duży postęp). MPFever też go nie usuwa, tylko zastępuje: autozapis gry jest wyłączony na czas sesji, a **host zapisuje świat sesji co N minut w pauzie wszystkich gier** (N z opcji gry, domyślnie 10; `launcher/Server.cs` `HostAutosaveTick`/`HostAutosave` 909-960), pod nazwami `autosave_<świat>_MPFever 1` i `2` na zmianę (zapis, w którym się gra, nigdy nie jest nadpisywany), pomijany gdy od ostatniego nic się nie zmieniło, z ostatnim zapisem przy zamknięciu hosta (`FinalKeep`). Słabe strony: zapisuje tylko host (klienci nie mają własnej kopii), zapis rozpoczyna się dopiero po zatrzymaniu zegarów wszystkich (czeka do 60 s), a interwał czyta z `settings.lua` Steama (u nas GOG: inna ścieżka).

**Projekt MF3**: `docs/AUTOSAVE_DESIGN.md` (P0: typ 13 lokalnie, działa od razu; P1: zapis zsynchronizowany na ticku T u wszystkich naraz, każdy peer ma własną kopię, interwał z samego autozapisu gry, zero nowych celów w grze poza krokowaniem). Zależność P1: krokowanie pod tick i pauza (dziś `show_sim_state` tylko loguje).
**Przyczyna zawieszenia [HIPOTEZA]**: wstrzymana komenda `GameSave` nigdy się nie kończy, więc UI zostaje w stanie "zapisuje" (`AutoSave` asertuje `!IsCurrentlySaving()`). Zgodne z uwagami MPFever o komendach wstrzymanych bez callbacku.
**Bez gry**: P0 (jest na gałęzi PR 24) i cały projekt P1 po stronie `sync/`/`core/`; zmiany `net/` jako prompt dla agenta; wszystko do potwierdzenia w grze.

## 3. Opakowanie `api.cmd` na drodze akcji z UI (`res.lua`)

**Przyczyna naszej awarii (z naszych plików)**: gra składa `filePath .. "@" .. doReplaceFn` (`::/gui/main/bootstrap_game.tl(27)`), czyli ścieżka pliku `*.script` + **nazwa** funkcji (tekst). U nas: `filePath = "game/ui/GameUI"`, `doReplaceFn` = funkcja, co wywróciło UI.

**MPFever [ICH KOD]** (`mpfever_ui.res.lua`, całość):
```
type = "react-replacement-config"
data = { filePath = "mpfever_1::/mpfever_ui.script", doReplaceFn = "doReplace", order = 1000 }
```
a `mpfever_ui.script.lua` zwraca tabelę modułu z `M.doReplace = function(replacementApi) ... end` (7079). Gra woła ją w stanie Lua UI przy starcie interfejsu. Wewnątrz (`install`, 190-300):
- oryginały trzymane w `package.loaded` (`api.cmd` to userdata i **nie przyjmuje nowych pól**); jedna instalacja na stan (`U.installed`);
- dla każdej fabryki z listy: `api.cmd[name] = function(...) local cmd = fn(...); tags[cmd] = {name, args}; return cmd end`, tagi w tablicy słabej `__mode="k"`;
- `api.cmd.sendCommand = function(cmd, cb, progress)`: bez tagu → natywnie; z tagiem → serializacja i wysyłka, a oryginalna komenda **nie idzie**; skrypt gry (most) używa **oryginałów**, żeby własne komendy nie wracały jako żądania gracza;
- `makeGameSetSpeedCmd`: żądanie `speed_req` (host decyduje), callback odpowiadany od razu `cb(nil, true, {})` (bez tego przyciski prędkości wiszą, #24), powtórzenia UI co klatkę ograniczone do 1/s.

**Propozycja**: dokładnie ta struktura: `mod/mf3_bridge/content/mf3_ui_wrap.script.lua` (moduł z `M.doReplace`), `mf3_ui_wrap.res.lua` z `filePath = "mf3_bridge_1::/mf3_ui_wrap.script"`, `doReplaceFn = "doReplace"`. Nasz kod `mf3_ui_wrap.lua` (tagowanie w słabej tabeli, pominięcie typu 17 i `ScriptingSendEvent`) już jest w tym kształcie; zmienia się wejście. Do dopisania: odpowiedź `cb` dla wstrzymanych komend, ograniczenie żądań prędkości.
**Bez gry**: kod i `tl check` tak; że to działa: nie (**[GRA]**, jedna próba: UI ładuje się i `api.cmd.sendCommand` jest owinięte, log z `doReplace`).

## 4. Przesunięcie licznika o 1 w `gs_guiUpdate` między instancjami

**Wyjaśnienie [HIPOTEZA, zgodna z naszymi notatkami]**: licznik czytany na wątku GUI w dowolnym momencie względem kroków symulacji; dwie niezależnie biegnące gry (brak krokowania pod tick) mają różne fazy, więc ±1 to wyścig, nie błąd. `docs/re_notes/command_layer_40444.md` §6 już mówi, że losowania GUI nie wpływają na symulację.
**MPFever [ICH KOD]** (`installRandom` 2282): ten sam pogląd, ale **generuje losowość deterministycznie per miejsce wywołania**: klucz = (czas gry, plik:linia z `debug.getinfo`, licznik losowań tego miejsca w tym czasie), a od #470 w kontekście zdarzenia silnika liczy się od początku zdarzenia. Powód: coś losowało co klatkę w pauzie, więc wspólny licznik losowań rozjeżdżał się (81 losowań przed pożyczkami, #51). Do tego pomija wywołania `update` z `dt=0` dla modów w sesji (liczba takich wywołań zależy od klatek PC).
**Propozycja**: (a) uznać `gs_guiUpdate` za poza zakresem determinizmu (wartość komend idzie w komendzie) i **wyłączyć GUI z porównań `mf3_logdiff`**; (b) po krokowaniu pod tick odczyt GUI z atomica publikowanego na granicy ticku (przesunięcie zniknie samo); (c) nasz reseed "raz na callback z (nonce, ref, updateCount)" jest odporny na liczbę losowań w callbacku, ale **nie na różną liczbę wywołań `dt=0` w pauzie**: do zmierzenia po krokowaniu (u MPFever to realny rozjazd).
**Bez gry**: (a) tak; (b)(c) po krokowaniu.

## 5. Alokacja odpowiedzi IPC dłuższych niż 15 znaków

**MPFever [ICH KOD]** (`GetenvHook` 6272, `InstallSharedMaint` ~6296, `MaintGetenv` 6161, `mpfever_eco.lua` 1274-1278): ma ten sam kanał in-process Lua -> natywny przez `getenv`, ale **łata importu CRT `getenv`** (`PatchImport(..., "api-ms-win-crt-environment-l1-1-0.dll", "getenv", ...)`), rozpoznaje własne klucze po prefiksie (`\x01MPFM...`), a resztę przepuszcza do oryginału. Odpowiedź to **`char*`** (statyczny napis lub bufor modułu); `std::string` buduje sama gra swoim alokatorem. Wniosek: problem alokatora u nas bierze się wyłącznie stąd, że hookujemy **wrapper** zwracający `std::string`, a nie wywołanie CRT **wewnątrz** niego.

**Nasze dane** (`docs/re_notes/lua_os_time_40444.md` §26, 32): wrapper `getenv` `0x3093b10` (6 callerów) woła IAT `getenv`; decyzja koordynatora brzmiała "nie hookować IAT" (dotknęłoby silnika). **MidHook na jednej instrukcji `call [getenv]` wewnątrz wrappera** nie dotyka IAT ani pozostałych callerów, a jest tym samym mechanizmem, którego już używamy dla `clock`, `_time64`, `strftime` (PR 19).

**Propozycja (zastępuje obecny hook wrappera dla IPC)**:
1. MidHook na `call [getenv]` w wrapperze: `rcx` = `const char*` z nazwą (czytamy bez `std::string`), wynik w `rax` = `char*` do bufora **per wątek** (`thread_local`, ważny do następnego wywołania na tym wątku; wrapper kopiuje go od razu do `std::string`). Klucze bez prefiksu `mf3.` przechodzą do polityki PR 19/oryginału. Zero alokacji po naszej stronie, brak założeń o `operator new`, brak układu `std::string` w kodzie.
2. Ograniczenie: `char*` kończy się NUL-em, więc ładunek binarny przez base64/hex (+33%/+100%); dla komend rzędu setek bajtów to mikrosekundy. Obecny `std::string` z jawną długością tego nie wymaga; do zmierzenia, czy narzut jest istotny (u nas nie powinien).
3. Fallback, gdyby wrapper nie wołał CRT `getenv` w przewidywalnym miejscu na jakiejś ścieżce: obecny hook wrappera + **sonda alokatora przy starcie** (oryginał na zmiennej >15 znaków przez `_putenv_s`, `HeapSize(GetProcessHeap(), 0, ptr) != (SIZE_T)-1`; negatywna = tryb ≤15 znaków z pobieraniem kawałków).
4. Docelowo (po v1): tabela funkcji C wstrzyknięta do stanów Lua przez API Lua (TPF3-MP, MIT; wg ich notatek): najszybsza, bez kodowania, wymaga rozwiązania funkcji API Lua przez resolver.
Plikowe IPC MPFever (`ui.log`, `native_ctl.txt`, `results.log`, pliki trzymane otwarte, AV ok. 9 ms na ponowne otwarcie) to ich wolniejszy kanał dla launchera i relay; **tego nie kopiujemy**.
**Bez gry**: zmiana hooka (kod, resolver, testy kodowania) tak; sam fakt, że wrapper woła `call [getenv]` raz i że `rcx` to `char*`: **[STAT]** z naszych notatek (1 do 4 miejsc wywołań na funkcję), do potwierdzenia jednym uruchomieniem.

## 6. Dodatkowe punkty

- **Pauza/prędkość przy `sync_intercept`**: u nas `GameClock::show_sim_state` tylko loguje (`sync_ports.cpp:125`), a oryginalna komenda typu 17 jest zrzucana bez callbacku. Dlatego nie wykonują się (nie błąd w kodeku). MPFever robi to w dwóch warstwach: (1) Lua odpowiada `cb` od razu i wysyła żądanie; (2) **krokowanie natywne**: podmiana jedynego odczytu prędkości w funkcji kroku (`StepsForBatch` 6788, wątek: 6659-6760) na liczbę kroków; **punkt stopu** zamiast round-tripów (przed 0.5.10 każda cudza budowa zatrzymywała grę na 1-3 s); `GameSpeed` utrzymywane równo z sesją, bo przyciski prędkości wracały do x1 przy zbijaniu estymaty. To jest nasze "krokowanie pod tick" (STATUS §4.2 pkt 2): kierunek potwierdzony, wymaga celu w 40444 i gry.
- **Koniec sesji po wyjściu do menu**: MPFever wykrywa **zmianę wskaźnika stanu gry w pętli symulacji** i brak iteracji, plus puls życia skryptu (>10 s = sesja martwa). U nas sesja "stoi tylko przy cofnięciu licznika" (STATUS). Propozycja: koniec sesji, gdy (a) hook pętli nie był wołany przez >N ms albo (b) zmienił się wskaźnik stanu/`CGameTime`. Wymaga hooka pętli (ten sam, co do krokowania i reseedu).
- **Budowa (typ 52)**: MPFever = rekord budowy po stronie Lua, odczyt `Proposal` przez refleksję (`__members`), zdarzenia `onPre/onPostBuildProposal` i `builder.*`, natywny `Add` wstrzymuje (`Held`, 2595) i zwalnia na stemplu, odtwarzanie jako `SimpleProposal`/pomocniki silnika. To dokładnie D-54. Kosztowne u nich: odczyt pola, które się nie udało = zrzut awaryjny ~0,1 s, kopia `deser(ser())` 0,2 s, budowa 2,3 MB. **Poprawa**: czytać wyłącznie udokumentowane pola z `api/tealdef` (lista stała), binarna `wire.lua` zamiast tekstowej serializacji, bez refleksji w gorącej ścieżce.
- **Wywołanie resyncu**: host `app.saveGame(name, cb, false, true)` w pauzie, reszta (i host) `app.loadGame(id, false)`. **Wykryty błąd w naszym `mf3_resync_core.lua` (`to_save_id`, linie 113-119)**: budujemy **zwykłą tabelę Lua**, a MPFever (`mpfever_menu.lua` 310-320, `mpfever_bridge.script.lua` 12081-12086) buduje **typowany obiekt**: `local id = api.type.SavegameId.new(); id.path = s.path; id.saveGameName = s.saveName; id.saveGameNamespace = ns` (ns z `app.SaveGameNamespace.getSavegame()`), i woła `app.loadGame(id, false)` (dwa argumenty, nie trzy). Silnik po cichu odrzuca zwykłe tabele w miejscu typowanych pól (nasze notatki z prior art, sekcja 2.3). Poprawka trywialna, bez gry; weryfikacja w grze.
- **Gdzie MPFever jest wolny (cel wydajnościowy)**: plikowe IPC i zewnętrzny proces (launcher + relay) zamiast TCP w procesie; obieg komendy 0,25-0,5 s; budowy trzymane 7-16 kroków; skrypty na 1 workerze + zwierzęta jednowątkowo (ok. 8% szybkości symulacji przy x4); marszalling przez refleksję i tekstowa serializacja; hash całego świata 0,26 s w jednej klatce; autozapis 2,4-4 s; spis całego stanu (census) do diagnostyki. Nasza przewaga: wszystko w jednym procesie (`mf3_bridge.dll`), TCP bezpośrednio, binarny protokół, hash plastrami. **Nie obiecujemy** przewagi, której nie zmierzyliśmy: pomiar dryfu i kosztu na 2 instancjach jest warunkiem.

## 7. Co robić bez gry

Wszystko poniżej da się napisać i sprawdzić w CI (`tl check`, testy jednostkowe), a potwierdzić dopiero w jednej sesji gry:
1. Dokumenty: nowa decyzja (zgoda na kopiowanie z MPFever, atrybucja), zmiana `AGENTS.md` §1, wpis MPFever w `THIRD_PARTY_LICENSES.txt` (przy pierwszym skopiowanym fragmencie), notatka D-03.
2. `mf3_ui_wrap.script.lua` + `res.lua` w formie MPFever, odpowiedź `cb` dla prędkości.
3. `to_save_id` jako `api.type.SavegameId.new()`; `app.loadGame(id, false)`.
4. IPC: MidHook na `call [getenv]` wewnątrz wrappera (`char*`) zamiast zapisu `std::string`; sonda alokatora jako fallback.
5. Odczyt licznika w hooku `GameTimeChanged` (atomic), bez wołania gettera z wielu wątków.
6. `mf3_logdiff`: pominąć `gs_guiUpdate`.

Wymagają gry/Ghidry: hook pętli symulacji (reseed, koniec sesji), krokowanie (`StepsForBatch`), `EntityExists`/`HasComponent`, NOP `TerrainTileBrush`.
