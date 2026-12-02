> ARCHIWUM (2026-12-01): prompt historyczny, jego treść weszła do `../session_prompt.md` albo test jest już wykonany. Ścieżki typu `spike/`, `os_time/`, `/mnt/project-files/` odnoszą się do dawnych plików projektu; odpowiedniki w repo: `docs/testing/mods/`, `docs/testing/archive/`.

# MultiFever3: paczka spike'a (sonda Lua)

Sonda tylko czyta i drukuje (`print`). Nic nie zmienia w grze poza jednym testem: owija `api.cmd.sendCommand` funkcją, która loguje wywołanie i przekazuje je dalej bez zmian. Nie została uruchomiona w grze (nie mam do niej dostępu), więc punkty oznaczone [HIPOTEZA] mogą nie zadziałać.

## Zawartość
- `mf3_spike/`: mod (`mod.json` + `content/mod.script.lua` + `content/res/config/game_script/mf3_spike.gs.lua`).
- `console_probe.lua`: ta sama sonda do wklejenia w konsoli w grze, bez instalowania moda.
- `collect.ps1`: zbiera wyniki do `spike_out\`.

## Instalacja
1. Skopiuj folder `mf3_spike` do folderu `mods` w userdata (wg wiki: Steam `C:\Program Files (x86)\Steam\userdata\<id>\3493540\local\mods`, GOG/Epic `C:\Users\<nazwa>\AppData\Roaming\Transport Fever 3\mods`). Tak, by `mod.json` leżał bezpośrednio w `mods\mf3_spike\`. Nazwa folderu nie ma znaczenia funkcjonalnego (wiki, Mod Definition).
2. W grze: nowa gra → SETTINGS → zakładka MODS → włącz "MF3 Spike Probe" → start (albo wczytaj zapis i włącz w SELECT OPTIONS → MODS).
3. Po wejściu do gry postaw kawałek toru lub budynek (żeby zobaczyć, czy komendy z UI przechodzą przez owinięty `sendCommand`), poczekaj ok. 30 s, zamknij grę.
4. `stdout.txt` jest nadpisywany przy każdym starcie gry, więc przed kolejnym uruchomieniem odpal:
   `.\collect.ps1 -UserDataDir "<folder userdata>" -Run 1`
5. Powtórz 5 razy (pełny restart procesu gry za każdym razem, `-Run 1` … `-Run 5`): porównujemy linię `pairs_order` i `rnd` między uruchomieniami (część C).
6. Raz, dla czystej kopii gry: `.\collect.ps1 -GameDir "F:\Transport Fever 3 - MultiFever3"` (hash i wersja exe, lista DLL, lista plików `.tl`, drzewo 2 poziomów).

## Test bez moda (konsola)
Klawisz pod ESC otwiera konsolę. Wklej całą zawartość `console_probe.lua` i ENTER. Wynik jest w konsoli i w `stdout.txt` (tag `console`). Konsola prawdopodobnie działa w stanie GUI [HIPOTEZA, handoff §5.3]; mod daje też wynik z innych etapów.

## Co odesłać
- `spike_out\` w całości: `run_1..5_probe.txt`, `exe_info.txt`, `dlls.txt`, `tealdef_files.txt`, `tree_depth2.txt`. Pełne `run_N_stdout_full.txt` zawierają log gry i mogą mieć ścieżki z nazwą użytkownika: przejrzyj przed wysłaniem albo odeślij tylko `*_probe.txt`.
- Sklep, z którego jest gra (Steam, GOG, Epic) i numer buildu z gry.
- Czy w grze pojawił się komunikat o błędzie przy włączaniu moda.

## Jak czytać linie MF3PROBE
Format: `MF3PROBE <etap> <klucz> <wartość>`. Etapy:
- `preRun`, `run`, `postRun`: funkcje z `mod.json` (udokumentowane w wiki: Mod Parameters & Scripts).
- `gs_update`, `gs_postUpdate`, `gs_handleEvent` (wątek silnika) i `gs_guiUpdate`, `gs_guiHandleEvent` (wątek GUI): game script. [HIPOTEZA] Strona wiki o game scriptach jest oznaczona "not yet adapted for Transport Fever 3"; brak tych linii oznacza, że TF3 inaczej rejestruje game scripty, i to jest sam w sobie wynik.
- `wrap`: wywołania owiniętego `sendCommand`.
- `console`: sonda z konsoli.

Jeśli gra nie widzi moda: wiki (Mod Definition) pokazuje w drzewie `content/mod.script.tl`, a tekst strony mówi o `.script.lua`; mod używa `.lua`. Daj znać, spróbuję wariantu `.tl`.

Nie objęte: część D (Ghidra). Wymaga przeczytania EULA (handoff §6.4), więc nie przygotowuję jej bez Twojej decyzji.
