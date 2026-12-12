# `os.*` w VM Lua gry (build 40444): fakty i deterministyczny czas

Cel: skrypty gry nie mogą widzieć zegara komputera, strefy ani zmiennych środowiska, bo to rozjeżdża instancje (lockstep). Ten plik zbiera fakty z `TransportFever3.exe` i opisuje, co robi `mf3_bridge.dll`.

Źródło faktów [STAT]: analiza statyczna kopii exe (Ghidra, `-readOnly -noanalysis`) i skan skryptów gry, wykonane przez lokalnego agenta Daniela. Pełny raport tego agenta nie trafił do repozytorium; tu jest skrót z jego wiadomości. Adresy to RVA builda 40444 (SHA-256 `FDD723F5...86AB`); kod ich **nie używa**, resolver znajduje cele w czasie działania (§3). Nic z tego nie było jeszcze uruchamiane w grze: **[GRA]** pojawi się po teście z `os_time/prompt_dla_lokalnego_agenta.md` w katalogu projektu.

## 1. Biblioteka `os` [STAT]

- Standardowa `luaopen_os` (`0x3050140`, Lua 5.2), wołana przez `luaL_openlibs` (`0x3040dc0`), potem przycinana przez sandbox gry (`0x302b700(state, false)`): zerowane `execute`, `exit`, `remove`, `rename`, `setlocale`, `tmpname` (w trzech pomocniczych loaderach przy `strict=true` znika całe `os`). Zgadza się z sondą: w skrypcie są `clock`, `date`, `difftime`, `getenv`, `time`.
- Tablica `luaL_Reg` w `.rdata` (`syslib` `@0x38b7650`, 11 wpisów i wpis zerowy): `clock` `0x304f940` (50 B), `date` `0x304f980` (947 B, 4 chunki `.pdata`), `time` `0x304fd40` (686 B, 6 chunków), `difftime` `0x304fff0` (87 B), `getenv` `0x304f800` (313 B).

## 2. Skąd biorą czas [STAT]

Wszystko przez IAT (`call qword ptr [rip+x]`), bez `QueryPerformanceCounter`:

| Funkcja Lua | Źródło |
| :--- | :--- |
| `os.clock` | IAT `clock` (jedyne wywołanie w exe), wynik dzielony przez `1000.0` i `lua_pushnumber` |
| `os.time()` | IAT `_time64` (14 wywołań w całym exe) |
| `os.time(tabela)` | IAT `_mktime64` (3 wywołania w exe), strefa i DST lokalne |
| `os.date` bez 2. argumentu | IAT `_time64` |
| `os.date("!...")` | `lang_util::ThreadSafeGmtime` (`0x308e3b0`, 1 caller) → IAT `_gmtime64` |
| `os.date("...")` bez `!` | `lang_util::ThreadSafeLocalTime` (`0x308e4a0`, 1 caller = `os_date`) → IAT `_localtime64` |
| format tekstowy | IAT `strftime` (1 wywołanie w exe), wołany po jednej konwersji |
| `os.difftime` | IAT `_difftime64`, czysta funkcja argumentów (deterministyczna) |
| `os.getenv` | wrapper C++ `0x3093b10` (6 callerów, w tym `luaopen_package` i 3 poza Lua) → IAT `getenv` |

Adresy Lua C API (nie używane przez nas, zapis na wypadek zastępowania całych funkcji): `lua_pushnumber` `0x303d770`, `lua_pushinteger` `0x303d6b0`, `lua_pushstring` `0x303d790`, `lua_pushlstring` `0x303d6f0`, `lua_pushnil` `0x303d750`, `lua_type` `0x303e340`.

## 3. Co robi bridge (`reseed=1`, domyślnie wyłączone)

Decyzja koordynatora: nie hookować IAT (dotknęłoby silnika), tylko funkcje `os_*` i `ThreadSafeLocalTime`. Wykonanie: **hook w środku funkcji, na instrukcji wywołania CRT** (SafetyHook `MidHook` na `call [clock]`, `call [_time64]`, `call [_mktime64]`, `call [strftime]`, `call [_localtime64]` i `call` do wrappera `getenv`). Hook pomija wywołanie (`rip` za instrukcją) i wpisuje wynik do rejestrów, więc nie potrzeba adresów Lua C API ani sygnatur funkcji gry; wywołania CRT poza tymi funkcjami są nietknięte. Moduły: `os_time.hpp/.cpp` (przenośne: czas gry, UTC, format), `symbol_resolver` (`resolve_os_time_targets`), `os_hooks.hpp/.cpp` (Windows).

Resolver (bez adresów, fail-closed): tablica `luaL_Reg` znaleziona po napisach (`clock`, `date`, `difftime`, `getenv`, `time` w jednej tablicy zakończonej wpisem zerowym, dokładnie jedna taka w obrazie), funkcje muszą mieć wpis w `.pdata`; miejsca wywołań po imporcie (`clock`, `_time64`, `_mktime64`, `strftime`, `_localtime64`, `getenv`) wewnątrz tych funkcji (1 do 4 na rodzaj i funkcję, hookowane wszystkie); `ThreadSafeLocalTime` = jedyna funkcja wołana z `os_date`, która woła `_localtime64`, i `os_date` jest jej jedynym callerem; wrapper `getenv` = funkcja wołana (`call rel32`) z `os_getenv`, która woła/skacze do IAT `getenv`. Przy aktywacji: bramka buildu (`kBuild40444`), sprawdzenie bajtów instrukcji w każdym miejscu (`FF 15` lub `E8`), import `_gmtime64` związany. Brak któregokolwiek = żaden hook, a `reseed` też zostaje wyłączony (wszystko albo nic).

Co zwracają hooki, **tylko wewnątrz callbacku skryptu** (callback tego wątku jeszcze trwa, ten sam mechanizm co reseed: `os_time_enter_callback`, `pending_is_live`; GUI Teal/kompilator i inne wątki dostają prawdziwe funkcje):

| Wywołanie | Wynik |
| :--- | :--- |
| `os.time()`, `os.date` bez czasu | `1704067200` (2024-01-01T00:00:00Z) + `updateCount * 50 / 1000` s |
| `os.clock()` | `updateCount * 50` ms (32 bit jak `clock_t`), czyli `updateCount * 0.05` s |
| `os.time(tabela)` | `_mktime64` czytane jako UTC (normalizacja pól jak w CRT, `wday`/`yday` uzupełnione, `isdst=0`; poza 1970..3000 daje -1) |
| `os.date` bez `!` | `_localtime64` zamienione na `_gmtime64`: kalendarz UTC |
| `%Z`, `%z` w formacie | `UTC`, `+0000` (podmieniany format przed `strftime`) |
| `os.getenv(...)` | `nil` |
| `os.difftime` | bez zmian |

`updateCount` to licznik z wejścia callbacku (ten sam, który seeduje `math.random`). 50 ms na update to jednostka umowna, nie pomiar. Epoka stała (nie zależy od nonce sesji), żeby wartość zapisana przez skrypt w zapisie gry znaczyła to samo po wczytaniu.

## 4. Nieustalone i ryzyka

- **[NIEZWERYFIKOWANE W GRZE]** wszystko wyżej. Do sprawdzenia w grze: czy po wywołaniu `clock` kod czyta `eax`/`rax` jako `clock_t`; czy `os_time` przekazuje do `_time64` `NULL` albo wskaźnik (hook obsługuje oba); wrapper `getenv` NIE zwraca `char*`: **[GRA, test PR 19 2026-12-02]** zwraca `std::string` MSVC (32 B) przez ukryty wskaźnik (`rcx` = wynik, `rdx` = `const std::string*` z nazwą); hook z `rax=0` zostawiał wynik niezainicjalizowany i wywracał grę (`0xc000000d` w destruktorze, na `os.getenv("TL_DEBUG")` z `base/tl.lua:807`). Poprawka: hook zapisuje pusty `std::string` (rozmiar 0, pojemność 15) w `*rcx` i zwraca `rcx`; `os.getenv` daje wtedy `nil`. Poprawka nie sprawdzona w grze; czy `strftime` dostaje format w `r8` (konwencja Windows x64: `rcx`=bufor, `rdx`=rozmiar, `r8`=format, `r9`=`tm`).
- Konwersje zależne od locale (`%c`, `%x`, `%X`, `%p`, nazwy dni i miesięcy) zakładają locale `"C"` (`os.setlocale` jest wyzerowane w sandboxie). Jeśli silnik woła `setlocale(LC_ALL, "")`, dwa komputery z różnym językiem mogą dać różny tekst. Nie sprawdzone; test na jednym PC tego nie wykryje.
- `os.clock()` w GUI (`gui/main/builtin.lua:317`, fallback) i inne skrypty GUI, które są callbackami `*Update`, widzą czas gry (w pauzie stoi). Do sprawdzenia, że UI działa normalnie (animacje, podwójne kliknięcie).
- `api.util.getLocalTime()` (używane w `game_time.script.tl:193`, `timeOfDayMode == "Local"`): **nie ustalono**, osobne źródło czasu w exe, którego hooki powyżej **nie obejmują**. Prompt do Ghidry w `os_time/prompt_dla_lokalnego_agenta.md` §C. Do czasu wyniku: w sesji nie używać trybu pory dnia `Local`.
- Skrypty `base/` [STAT] (5060 plików `.lua`/`.tl`: 609 luźnych i 4451 w 1092 `.zip`): `os.time()` nie służy za seed. Jedno użycie w logice symulacji: `game_mechanics.zip::game_mechanics/game_time/game_time.script.tl:193`, `os.date("*t", api.util.getLocalTime())` i `makeGameSetTimeOfDayCmd`, tylko w trybie `Local`. Poza tym: fallback GUI `os.clock()` (`gui/main/builtin.lua:317`), `os.getenv` w kompilatorze `base/tl.lua` i nieużywanym `base/debugger.lua`, zakomentowane `os.time()` w `gui/menu/new_game_react_util.tl:9`. W `dlcs/` i `mods/` gry: 0 trafień.

## 5. `debug` i `package` [STAT] + [GRA]

Nie są pełne (koryguje wcześniejszy zapis w `command_layer_40444.md` §7): sandbox `0x302b700(state, false)` zeruje 14 z 16 funkcji `debug`, zostają `debug.getinfo` i `debug.traceback` (`getlocal` i `getupvalue` są `nil`, zgodnie z `docs/spike_40444.md`). Z `package` sandbox usuwa `loadlib`, `path`, `cpath`, `preload`, `loaders`, `seeall`, a `base/init.lua` nadpisuje `package.searchers` własnym `filePathSearcher`; zostają `config`, `loaded`, `searchers` i `searchpath` (`0x3054680`).
