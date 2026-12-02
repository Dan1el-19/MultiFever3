> ARCHIWUM (2026-12-01): prompt historyczny, jego treść weszła do `../session_prompt.md` albo test jest już wykonany. Ścieżki typu `spike/`, `os_time/`, `/mnt/project-files/` odnoszą się do dawnych plików projektu; odpowiedniki w repo: `docs/testing/mods/`, `docs/testing/archive/`.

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
Na bazie `spike/mf3_spike` (jego `mod.json`/`modinfo.json`, osobne `modId`, np. `mf3_ui_probe_1`). Zawartość:
1. Wtyczka na `ModEntryPointExtension` z panelem: stały tekst `MF3 UI probe OK` i jeden przycisk `Ping`. Składnia dokładnie wg A.
2. Po kliknięciu `Ping` (każdy punkt osobno, błąd jednego nie blokuje reszty, wszystko w `pcall`, wynik do `print` z tagiem `MF3UI`):
   a. licznik kliknięć w stanie komponentu, widoczny w panelu (dowód reakcji);
   b. `makeScriptingSendEventCmd` z `id="mf3_ui"`, `name="ping"`, `param={n=<licznik>}` przez `api.cmd.sendCommand` (kierunek UI -> silnik; wiadomo, że dociera do `handleEvent` w silniku);
   c. `api.gui.fireGuiScriptEvent` (jeśli jest w A) z tym samym id/name, żeby sprawdzić, czy `guiHandleEvent` w game script go widzi;
   d. `app.saveUserdata` z kluczem `mf3_ui_ping` i wartością licznika, oraz `app.getAllUserdata`/`loadUserdata` odczyt (kanał plikowy; kierunek bridge -> UI to hipoteza, do sprawdzenia w C).
3. Game script (`*.gs.lua` jak w `spike/`): w `handleEvent` (silnik) i `guiHandleEvent` loguj `MF3UI` + src/id/name/param oraz `updateCount`, żeby było widać, który wątek odebrał zdarzenie.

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
