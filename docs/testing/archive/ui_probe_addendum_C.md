> ARCHIWUM (2026-12-01): prompt historyczny, jego treść weszła do `../session_prompt.md` albo test jest już wykonany. Ścieżki typu `spike/`, `os_time/`, `/mnt/project-files/` odnoszą się do dawnych plików projektu; odpowiedniki w repo: `docs/testing/mods/`, `docs/testing/archive/`.

# Dodatek do części C próbki UI (do uruchomienia razem z testem w grze)

Źródło pytań: docs/UI_DESIGN.md §6 (gałąź `claude/project-thread-ncls7c`). Odpowiedzi do ui_discovery.md (odczyt plików gry, bez gry) i do wyników C (w grze).

## Bez uruchamiania gry (odczyt `gui/` w katalogu gry, tak jak w części A)
1. Pole tekstowe: czy w `gui/` jest komponent wprowadzania tekstu (np. `TextInput`/`InputField`/`EditBox`, szukaj w `gui/**` i `game_react_globals`)? Podaj jego sygnaturę i przykład użycia (kształt, nie kod). Potrzebne: IP, port, nazwa gracza.
2. Ponowne otwarcie okna: jak inne mody/okna gry otwierają singleton po zamknięciu (przycisk na pasku, skrót klawiszowy, zdarzenie)? Czy `addSingletonWindow` da się wywołać z reakcji na zdarzenie (np. `guiHandleEvent` albo hook klawisza)? Czy w `game.tl` są inne niewidoczne/widoczne punkty rozszerzeń poza `ModEntryPointExtension` (np. w pasku bocznym albo menu gry po ESC)?
3. Rozmiar i pozycja `builtin.Window`: czy da się ustawić pozycję/rozmiar/zwinięcie, czy okno jest zawsze modalne/przesuwalne?

## W grze (część C)
4. Czy okno otwiera się samo po wejściu do gry (po wczytaniu zapisu) i czy po zamknięciu można je otworzyć ponownie? Jak?
5. Czy `app.saveUserdata` z poziomu stanu GUI zapisuje plik, gdzie i w jakim formacie, i czy plik zmieniony z zewnątrz jest widoczny przez `loadUserdata` bez restartu gry.
