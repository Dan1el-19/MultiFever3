# Architektura `MultiFever3` v1

Status: v1 (uproszczone MVP). Zastępuje oryginalną specyfikację "v1.0-frozen". Fakty oznaczone **[DO WERYFIKACJI]** wymagają spike'u na Windowsie (`docs/SPIKE.md`). Szczegóły ramek: `docs/PROTOCOL.md`.

## 1. Zakres i ograniczenia

- Cel: niezależny mod multiplayer do *Transport Fever 3*. Docelowo Windows x64; IP-only (IPv4/IPv6), bez Steamworks, bez zewnętrznego launchera.
- Język natywny: **C++23**. Rust rozważony i odrzucony.
- `core/` jest przenośne (MSVC, Clang, GCC) i budowane/testowane w chmurze (Linux + Windows). `game_bridge/` i `proxy/` są tylko dla Windows x64.
- Reżim prawny: clean-room. Zakaz kopiowania i parafrazowania kodu `MPFever` (GPL-3.0), `SwiftFever`, `FeverLink3` w całości, bez wyjątku wersji. Dozwolone źródła: ten kod, oficjalne definicje typów gry (`base/tealdef`, `api/tealdef`), oficjalna dokumentacja, własne wyniki spike'u.
- Licencja repo: obecnie GPL-3.0 (plik `LICENSE`, ustawiony przy tworzeniu repo). Oryginalna spec zakładała własną licencję autora. Obowiązuje GPL-3.0; finalność do potwierdzenia (`docs/DECISIONS.md` D-03), nie zmieniać bez polecenia właściciela.
- Zależności: wyłącznie permisywne (BSL-1.0, MIT, BSD, Apache-2.0). Wersje i licencje: `THIRD_PARTY_LICENSES.txt`.

## 2. Decyzje v1

| Obszar | v1 | Odłożone (v2) |
| :--- | :--- | :--- |
| Wstrzykiwanie | proxy `version.dll` + SafetyHook (Zydis) | |
| Podział kodu | `core/` (czyste C++23) + `game_bridge/` | |
| Sieć | jedno połączenie TCP | drugi kanał bulk |
| Synchronizacja | lockstep, host jako sekwencer, bariera ticków | PID pacing |
| Desync | tanie sumy z API Lua; resync = pełny reload save'a hosta | Merkle po ECS, delty Zstd, `IStatePatcher` z wpisami |
| Hooki | tabela celów bez offsetów i AOB; fail-closed | |
| Determinizm | hook `luai_makeseed` (chyba że spike pokaże deterministyczne `pairs()`) | CORE-MATH/IAT dopiero po pomiarze dryfu |
| Mody | identyczny zestaw modów i parametrów (hash w handshake) | `allModParams`, runtime probe `lua_State`, `mf3_sdk` |
| Firmy | najpierw wspólna firma; `acting_company_id` w protokole od początku | Separate Companies (Faza 4) |
| SHA-256 | BCrypt (Windows) w `game_bridge/`, `Hash256` w `core/` | |
| Kompresja | zstd (BSD-3-Clause) tylko dla transferu save'a | |

Kolejność prac: spike na Windowsie → v1 ze wspólną firmą → Separate Companies. Pierwszy kod w grze mierzy dryf na 2 instancjach.

## 3. Filary techniczne

### 3.1. Wstrzykiwanie i hooki (`proxy/`, `game_bridge/`)
- `version.dll` ładuje `mf3_bridge.dll` i przekazuje eksporty do systemowego `version.dll`.
- Hooki inline wyłącznie przez SafetyHook. Zydis jako zależność (vcpkg).
- **Tabela celów** to mały, wygenerowany nagłówek (`target_table.gen.hpp`), bez offsetów i bez AOB. Zawiera tylko: nazwy klas RTTI, unikalne stringi asercji, nazwy funkcji Lua i nazwy importów z opisem kształtu funkcji, rozwiązywane w runtime. Wszystko inne wyznacza `symbol_resolver` przy starcie.
- **Kotwice** (spike: `docs/spike_40444.md` §9):
  - `CommandList`, `apply_command`, `ecs::Engine`, `ecs::ComponentManager`: główną kotwicą są xrefy stringów asercji i nazw funkcji (`Engine` i `ComponentManager` nie mają własnego RTTI). Tam, gdzie funkcja nie ma własnego stringu (`CommandList::Add`, dyspozytor), resolver dochodzi do niej od lambd `CGame` (RTTI) i od funkcji z asercją.
  - `makeseed`: skan wywołań importu `_time64` w IAT i walidacja kształtu (dokładnie jeden bezpośredni caller, którego adres funkcja pobiera; to `lua_newstate`).
- Resolver idzie po chained unwind info w `.pdata` do wpisu głównego. Każdy cel musi dać dokładnie jednego kandydata.
- **Fail-closed:** jeśli którykolwiek krytyczny cel nie przejdzie walidacji, moduł blokuje Host/Join, loguje powód i pokazuje komunikat w UI. Zakaz cichego wyłączania pojedynczych hooków.
- Hash aktywnych hooków trafia do handshake (sesja asymetryczna jest wykluczona).
- Potwierdzone w spike'u (build 40444): RTTI w exe, Lua 5.2.2 statycznie, `makeseed` jako osobna funkcja. `api.cmd` da się owinąć w Lua, ale budowa gracza tamtędy nie przechodzi, więc przechwyt jest natywny.

### 3.2. Transport (`core/net`, `game_bridge/net`)
- `ITransport` w `core/` (nieblokujący, bufory po stronie rdzenia). Implementacja WinSock2 w `game_bridge/`, implementacja gniazd BSD do testów w `tests/`.
- Binarne ramkowanie w `docs/PROTOCOL.md`. Parsowanie ramek jest odporne na złośliwe dane (limity przed alokacją) i testowane fuzzowo.

### 3.3. Lockstep (`core/lockstep`)
- Klient przechwytuje komendę gry natywnie na `CommandList::Add` (narzędzia budowy i `api.cmd` z interfejsu; komendy symulacji go omijają, potwierdzenie w grze do zrobienia) i zamiast wykonać ją lokalnie wysyła `CMD_SUBMIT` do hosta. Odtwarzanie budowy ze zdarzeń Lua odrzucone.
- Host kolejkuje komendy, wyznacza tick, rozsyła `TICK_BUNDLE` (każdy tick). Wszyscy wykonują komendy w identycznej kolejności na `target_tick`.
- Bariera: klient nie przekracza `granted_tick`, wstrzymanie przez oficjalne API gry.
- Kolizje budowy: kolejność hosta rozstrzyga, silnik odrzuca drugi build. Callback Lua jest wstrzymany do wykonania komendy. Deduplikacja wyburzeń i przestrzenne bbox: v2.

### 3.4. Determinizm
- `luai_makeseed`: zsynchronizowane ziarno z `HELLO_ACCEPT.lua_seed` (v1). `pairs()` jest niedeterministyczne także między stanami Lua jednego procesu. Stały seed nie obejmuje kluczy hashowanych po adresie (tabele, userdata).
- Pierwszy kod w grze to **pomiar dryfu** na 2 instancjach i 2 CPU. CORE-MATH i przekierowanie importów matematycznych dopiero, gdy pomiar pokaże dryf od `sin/cos/exp/log/pow`.
- Żadnego niedeterministycznego kodu w ścieżce symulacji: zakaz `std::unordered_*` tam, gdzie kolejność iteracji wpływa na logikę lub hash.

### 3.5. Desync i resync (`core/sync`)
- `STATE_SUM`: tanie sumy z API Lua (kasa, liczba encji, tick). Host porównuje co `state_sum_interval_ticks`.
- Rozbieżność ⇒ diagnostyka (5.3) ⇒ resync całej sesji: host zapisuje save, kompresuje zstd, wysyła chunkami, wszyscy ładują z nowym `world_session_nonce`.
- Interfejsy pod v2 (`IStateHasher`, `IStatePatcher`) istnieją w `core/` jako czyste interfejsy bez implementacji.

### 3.6. Firmy
- `acting_company_id` w każdej komendzie od początku. W v1 jedna wspólna firma.
- Faza 4: `ScopedCompanyContext` (RAII, wątek symulacji) powiązany z `world_session_nonce`; bramka `PlayerOwned`. Zakaz globalnego nadpisywania `getPlayer()` bez strażnika.

### 3.7. Mody i UI (`mod/`)
- Skrypty w Teal (`.tl`), ładowane natywnie przez TF3; lokalnie `tl check` z `tlconfig.lua`.
- UI przez `ModEntryPointExtension`. Bez hookowania Vulkana, bez ImGui, bez bundlerów JS/TS.
- v1: identyczny zestaw modów u wszystkich (`mod_set_sha256`): kolejność ładowania, wersje i zawartość modów oraz aktywne DLC (`docs/MOD_SET.md`). Przy starcie sesji statyczny skan Lua modów daje ostrzeżenie (`tools/mod_scan`), nie blokadę.

## 4. Struktura repozytorium (docelowa)

```text
MultiFever3/
├── AGENTS.md  ENTRY.md  LICENSE  THIRD_PARTY_LICENSES.txt
├── CMakeLists.txt  CMakePresets.json  vcpkg.json
├── .clang-format  .clang-tidy  .github/workflows/ci.yml
├── docs/            ARCHITECTURE.md  PROTOCOL.md  SPIKE.md  re_notes/
├── core/            mf3_core: types, net (frame, protocol, transport), lockstep, sync, company, diag
├── game_bridge/     mf3_bridge.dll: hooks, symbol_resolver, winsock_transport, lua_bridge, sha256_bcrypt
├── proxy/           version.dll
├── mod/             mod TF3 (Teal)
├── tests/           core/ (Catch2), integration/
└── tools/           ghidra/ (generator target_table.gen.hpp), harness/
```

Etap szkieletu zawiera tylko to, co istnieje: `core/` (pusty cel), `tests/` (jeden test) i konfigurację. Pozostałe katalogi powstają razem z kodem.

## 5. Diagnostyka

### 5.1. Dziennik komend
Dziennik `commands-out.log`: tick, `acting_company_id`, `client_id`, `cmd_kind`, skrót `cmd_data`. Faza 1.

### 5.2. Logowanie
Każdy fail-closed zapisuje przyczynę (który cel, jaką metodą rozwiązywany).

### 5.3. Zrzut diffu desyncu
Przy rozbieżności host zapisuje: dziennik komend z ostatnich N ticków i sumy `STATE_SUM` obu stron dla pierwszego rozbieżnego ticku. Faza 1 (nie Faza 3). Wspólny format dla harnessu 2 instancji.

## 6. Build i weryfikacja

- Presety CMake (`CMakePresets.json`): `linux-clang` (z clang-tidy), `linux-gcc`, `windows-msvc`, `windows-mingw`. (Wcześniejsze nazwy `core-test`, `win64-debug`, `win64-relwithdebinfo` z pierwszej wersji tego dokumentu są nieaktualne.)
- Zależności przez vcpkg w trybie manifestu (`vcpkg.json`, baseline przypięty).
- CI w GitHub Actions: Linux (clang i gcc) oraz Windows (MSVC), `ctest` na każdym presecie. Do 2026-12-01 praca i buildy odbywały się w chmurze; od tej pory właściciel pracuje w lokalnych sesjach (`docs/STATUS.md` §6), ale CI pozostaje bramką dla merge. Testów w uruchomionej grze (2 instancje) nie da się wykonać w chmurze: wymagają Windows z grą.
- Wersje narzędzi i obrazów runnerów: `AGENTS.md` §4.

## 7. Fazy i DoD

- **Faza 0: spike (Windows).** DoD: wyniki `docs/SPIKE.md` w `docs/spike_40444.md`; decyzje: hook `api.cmd` w Lua vs natywnie, `makeseed`, lista celów runtime. Status: spike wykonany 2026-12-01, przechwyt komend natywny; proof of concept (proxy, bridge, hook `makeseed`) sprawdzony w grze.
- **Faza 1: szkielet i determinizm.** DoD: `core/` buduje się w CI (Linux/Windows) z testami; proxy ładuje `mf3_bridge.dll`; `symbol_resolver` rozwiązuje cele z tabeli w trybie fail-closed; pomiar dryfu na 2 instancjach i 2 CPU; dziennik komend i zrzut diffu (5.3).
- **Faza 2: lockstep, wspólna firma.** DoD: jedno TCP, handshake z hashami, lockstep z barierą, UI Host/Join (`tl check` = 0), grywalna sesja 2 graczy w jednej firmie.
- **Faza 3: detekcja desyncu i resync.** DoD: `STATE_SUM`, resync pełnego save'a po wymuszonej rozbieżności, test na 2 instancjach.
- **Faza 4: Separate Companies.** DoD: `ScopedCompanyContext`, bramka `PlayerOwned`, sesja 2 firm.

## 8. Fakty niepotwierdzone

| Fakt | Stan po spike'u (`docs/spike_40444.md`) |
| :--- | :--- |
| TF3 używa Lua 5.2 | potwierdzone: 5.2.2 |
| RTTI w exe | włączone; `ecs::Engine` i `ecs::ComponentManager` bez własnego RTTI |
| `api.cmd` da się owinąć w Lua i przechodzą przez niego komendy UI | częściowo: akcje interfejsu tak, budowa drogi nie |
| `pairs()` niedeterministyczne między procesami | potwierdzone; z hookiem `makeseed` jedna kolejność dla kluczy tekstowych (5 uruchomień, 1 komputer, `docs/spike_40444.md` §5.1) |
| `makeseed` wydzielona funkcja | potwierdzone (analiza statyczna) |
| Budowy z C++ i `api.cmd` przechodzą przez `CommandList::Add` | analiza statyczna; test w grze otwarty |
| Rozmiar save'a, zakres współrzędnych świata | częściowo: mała nowa mapa 18,7 MB |
| Dryf matematyki między CPU | otwarte, Faza 1 |
| EULA vs reverse engineering | brak zapisu w EULA zaszytej w grze; właściciel zezwolił (nie jest to porada prawna) |

## 9. v2 (poza zakresem)

Merkle po ECS, `ecs_reader`, delty Zstd, PID pacing, `IStatePatcher` z implementacjami, CORE-MATH/IAT, `allModParams`, runtime probe, `mf3_sdk`, szyfrowanie i hasło sesji, reconnect.
