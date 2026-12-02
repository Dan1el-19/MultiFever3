> ARCHIWUM (2026-12-01): prompt historyczny, jego treść weszła do `../session_prompt.md` albo test jest już wykonany. Ścieżki typu `spike/`, `os_time/`, `/mnt/project-files/` odnoszą się do dawnych plików projektu; odpowiedniki w repo: `docs/testing/mods/`, `docs/testing/archive/`.

# Prompt dla lokalnego agenta: test licznika reseedu i fakty do os.time/clock/date

Repo: Dan1el-19/MultiFever3, PR 10 (gałąź `claude/project-thread-vjfhrr`). Gra: `C:\GOG Games\Transport Fever 3`, build 40444. Innych instalacji nie ruszaj. Pracuj na KOPII zapisu (zapis testowy), nie na jedynym zapisie.

## A. Test w grze (licznik GameTime.updateCount)
1. Zbuduj `mf3_bridge.dll` z gałęzi PR 10 (preset `windows-msvc` lub `windows-mingw`), wgraj jak dotąd (version.dll proxy + mf3_bridge.dll).
2. `%APPDATA%\Transport Fever 3\mf3\config.txt`:
   ```
   log_scripts=1
   reseed=1
   ```
3. Uruchom grę, wczytaj zapis testowy, zostaw 2-3 minuty na normalnej prędkości, potem 30 s w pauzie, zamknij grę.
4. Z `mf3\bridge.log` i `mf3\commands.log` zbierz i wklej:
   - linię `reseed ACTIVE: ... counter=GameTime.updateCount (...)` (jeśli jest `reseed DISABLED`, wklej ją i przerwij: to znaczy, że cel nie rozwiązał się na prawdziwym exe),
   - wszystkie `gametime entity=...`, 10 pierwszych i 10 ostatnich `gametime sample ...`,
   - 10 `reseed pending ...`,
   - ostatnią linię `reseed callbacks=... nocounter=...`.
5. Porównanie z Lua: sonda `spike/mf3_spike` (patrz `spike/README.md`) loguje `tickCount` i `updateCount` ze skryptu. Sprawdź, że `updateCount` z linii `gametime sample` zgadza się z tym, co widzi Lua (w tej samej sekwencji `Update`), a w pauzie stoi (`tickCount` rośnie, `updateCount` nie).
6. Jeśli gra się wywróciła: wklej ostatnie 30 linii `bridge.log` i `commands.log` oraz czas awarii. Najpierw podejrzane: wywołanie gettera komponentu (`engine` z rdx `GameScriptSystem::Update`, encja z `CGameTime+0x10`).
7. Dwie instancje (opcjonalnie, jeśli się da): ten sam zapis, `world_nonce` = 0 w obu (bez sesji). Dla tych samych `updateCount` i referencji skryptu seed w `reseed pending` ma być identyczny.

## B. Fakty z exe do os.time / os.clock / os.date (Ghidra, tylko odczyt, na kopii)
Zapisz w `docs/re_notes/` (nowy plik lub §7 `command_layer_40444.md`), z oznaczeniem [STAT]/[GRA]:
1. Czy `os` w VM to standardowa `luaopen_os` z usuniętymi wpisami (w sondzie są tylko `clock, date, difftime, getenv, time`) czy własna tabela. Adresy funkcji C dla `clock`, `date`, `time`, `difftime`, `getenv`. Kotwica: tablica `{char* name, fn}` w `.rdata` z tymi napisami.
2. Skąd każda czyta czas: które importy (`_time64`, `clock`, `QueryPerformanceCounter`, `localtime`/`gmtime`/`strftime`, `mktime`), czy przez IAT (`call [rip+x]`), czy inline.
3. Adresy `lua_pushnumber`, `lua_pushinteger`, `lua_pushstring` (jeśli zastępujemy całą funkcję), albo uzasadnienie, że wystarczy hook na wywołaniu CRT wewnątrz `os_*`.
4. Czy skrypty z `base/` (katalog gry) używają `os.time/clock/date/getenv` w logice (grep po `*.lua`/`*.tl`), czy tylko w logach.
5. Czy `debug.getinfo/getlocal/getupvalue` i `package` są pełnymi bibliotekami (do listy źródeł niedeterminizmu).
Nie zgaduj: czego nie da się ustalić, zapisz jako "nie ustalono" z opisem, co sprawdziłeś.
