# `mod_set_sha256` v2: mody, kolejność, DLC

Dotyczy pola `mod_set_sha256` w handshake (`HELLO_REQ`). **Format ramki się nie zmienia** (nadal `u8[32]`); zmienia się tylko to, co trafia do skrótu. Czysta część (`core/modset/`) i kolektor manifestu z dysku (`game_bridge/`) są gotowe i przetestowane, a od D-83 **podpięte do handshake'u** (`handshake_hashes.*`, wątek roboczy przy starcie sesji; lista aktywnych: wszystkie zainstalowane mody po id albo `sync_mods=<id>,<id>`, `sync_verify=0` wyłącza; N1 nadal otwarte); strumieniowy SHA-256 przez BCrypt jest w `mf3::bcrypt` (Windows). Otwarte pozostaje **skąd w działającej grze wziąć listę aktywnych modów** (sekcja 4, N1).

Oznaczenia: **[GRA]** zaobserwowane w grze (logi spike'a), **[STAT]** analiza statyczna, **[NIEUSTALONE]** brak potwierdzenia.

## 1. Decyzja

Skrót obejmuje:
1. aktywne mody w **ścisłej kolejności ładowania** (pozycja wchodzi do skrótu),
2. dla każdego: `modId`, `revision`, skrót parametrów, listę plików `{ścieżka, rozmiar, SHA-256}` (zawartość, więc także zmieniony plik o tym samym `modId`),
3. aktywne **DLC** (zbiór, sortowany bajtowo po id) w tej samej postaci co mod.

Gracze z różnym zestawem, wersją, zawartością, kolejnością lub DLC dostają `MOD_MISMATCH` (bez zmian w kodach odrzucenia). Skrót nie mówi, **co** się różni; diagnostyka różnic (które paczki) idzie do logu lokalnie, a nie przez sieć.

## 2. Gdzie jest liczony

| Element | Miejsce | Stan |
| :--- | :--- | :--- |
| Kanoniczne bajty i skrót (czysta funkcja) | `core/include/mf3/core/modset/mod_manifest.hpp`, `core/src/mod_manifest.cpp` | gotowe, testy `tests/modset/` |
| Interfejs SHA-256 | `ISha256` w `core/hash.hpp` | istnieje |
| Odnalezienie pakietów na dysku, wybór aktywnych, skrót plików → `ModSetManifest` | `game_bridge/include/mf3/bridge/mod_collect.hpp`, `mod_json.hpp` (biblioteka `mf3::resolver`, przenośne `std::filesystem`, testy `tests/bridge/test_mod_collect.cpp`, `test_mod_json.cpp`) | gotowe |
| **Lista aktywnych modów** (kolejność + `modParams`) z wczytanego zapisu | do ustalenia (sekcja 4, pkt N1) | **niezrobione** |
| SHA-256 przez BCrypt (`ISha256`) i strumieniowy skrót pliku (`IFileHasher`, kawałki 1 MiB) | `game_bridge/include/mf3/bridge/bcrypt_sha256.hpp` (cel `mf3::bcrypt`, tylko Windows) | gotowe; testy `tests/bridge/test_bcrypt_sha256.cpp` (znane odpowiedzi, granice kawałków) biegną tylko na Windows w CI. Ten sam kod produkcyjny `ISha256` dla całego mostu |
| Wpięcie skrótu do `HostHandshakeConfig` / `SessionConfig` | wołający dostaje `Hash256` z `mod_manifest_hash`; `core/net` i `net/` bez zmian | do zrobienia przy podpięciu |
| Ostrzeżenie skanera przy starcie sesji | `tools/mod_scan` (biblioteka `mf3::modscan`) wołana z mostu | narzędzie gotowe, podpięcie otwarte |

Stara funkcja `mod_set_hash` / `canonical_mod_set` / `ModFileEntry` w `core/net/handshake.*` (v1: posortowane pliki, bez kolejności i DLC) zostaje nietknięta i staje się nieużywana po podpięciu v2. Co z nią zrobić, decyduje agent prowadzący `net/` (prompt: `docs/testing/archive/modset_net_agent.md`).

## 3. Kanoniczny format v2

Little-endian, bez floatów (jak reszta protokołu). Pola tekstowe: `u16` długość + UTF-8.

```
"MF3MSET\0"                        8 B
u32 format = 2
u32 mod_count
  mod_count × entry                w podanej kolejności ładowania
u32 dlc_count
  dlc_count × entry                posortowane bajtowo po id

entry = string id
        u32 revision
        u8[32] params_sha256       same zera = brak parametrów
        u32 file_count
        file_count × { string path, u64 size, u8[32] sha256 }   posortowane bajtowo po path
```

Walidacja (błąd `BadValue`): pusty id, powtórzony id (osobno w modach i w DLC), pusta ścieżka, powtórzona ścieżka, ścieżka bezwzględna, `.`/`..`, pusty segment, `\` lub `:` w ścieżce. `TooLarge`: napis > 65535 B. Test „golden” w `tests/modset/test_mod_manifest.cpp` zamraża układ bajtów; zmiana formatu wymaga podbicia `kModSetFormat`.

Ten sam `id` jako mod i jako DLC daje inny skrót (osobne listy).

## 4. Co wiadomo, a co nie

Źródło: spike (`docs/spike_40444.md`, logi) i statyczna część testu modów (raport lokalnego agenta z 2026-12-01: `modset_40444_static.md`, dekompilacja `ghidra_modset.c`; surowe pliki u Daniela w `C:\Users\Daniel\mf3_re\modset\`, w repo ich nie ma).

### Ustalone
- **Prawda dla sesji = lista aktywnych modów wczytanego zapisu**, nie `settings.lua` **[STAT]**. Zapis `.sav` (zstd, po rozpakowaniu `tf**`, v605) ma uporządkowany wektor `GameModDesc` (`modId`, `modSource`, `modhubModId`, `name`, `severityRemove`) oraz zserializowaną mapę `modParams`. Gra loguje uporządkowaną listę dopiero przy wczytaniu zapisu (blok `+ Active mods:`). Przy równym `save_sha256` kolejność i parametry są więc z założenia identyczne; skrót nadal je zawiera (obrona w głębi), a realnie weryfikuje **zainstalowaną zawartość** i DLC.
- `settings.lua` → `mainMenuState.activeModsState` (uporządkowana tablica) i `activeModsParamsState`: to wybór gracza w menu, **nie** źródło dla sesji. `profile.lua` listy modów nie trzyma.
- Kolejność w UI jest ręczna (`moveMod`, numer pozycji, walidacja `loadBefore`) **[STAT]**.
- Mapowanie `VFS`: `UserProfile::RefreshMods` → `UpdateBaseFileSystemMods` montuje **wszystkie** zainstalowane pakiety w kolejności tablicy mieszającej, niezależnie od aktywności; kolejność wierszy `new ModHubMod was installed` nie jest kolejnością ładowania **[STAT/GRA]**.
- Trzy źródła **[GRA]**: wbudowane `<gra>\mods\release\<folder>` (13 szt.; **nie** są automatycznie aktywne, w próbnym zapisie aktywny był tylko `urbangames_no_costs_1`), DLC `<gra>\dlcs\<folder>`, mody użytkownika `%APPDATA%\Transport Fever 3\mods\<folder>`.
- **DLC**: oba (`urbangames_deluxe_upgrade_pack`, `urbangames_preorder_pack`) mają w `mod.json` `"autoActivate": true`, `"cosmetic": true`, `"severityRemove": "Warning"` i są aktywne mimo „mod.io backend for Galaxy is disabled". Reguła kolektora: DLC aktywne = `autoActivate` albo wymienione w liście aktywnych.
- **Id** = `modId` z `mod.json`. Przyrostek `_1` (`urbangames_tycoon_1`) jest wpisany ręcznie w `modId`; silnik go nie dokleja, kampania i DLC go nie mają. Wszystkie pakiety mają `"revision": 1`. Folder nie jest id (kolektor mapuje po `modId`).
- **Pakiet**: stabilne `mod.json` + `content/`. Generowane/cache, wykluczone: `_content.json` (indeks ścieżek, rozmiarów i offsetów ZIP, bez skrótów; brak go w modach użytkownika), `texture_metadata_cache.lua`, globalny `%APPDATA%\Transport Fever 3\mods\texture_cache\` (folder bez `mod.json`, kolektor go pomija). Nie liczymy też `_metadata/`, `maps/`, `tealdef/`.
- **Parametry modów**: mechanizm istnieje (`mod.json:params`), w instalacji używa go tylko `base\mod.json` (38 parametrów); trafiają do `settings.lua` (`activeModsParamsState`, klucz `""` = ustawienia bazowe gry) i do zapisu (`modParams`).
- Sandbox Lua: `io`, `loadfile`, `dofile`, `package.loadlib` nie istnieją; `os` ma tylko `clock`, `date`, `difftime`, `getenv`, `time` **[GRA]**. Skaner ostrzega mimo to.
- Skaner na prawdziwej instalacji: 28 plików, 0 ostrzeżeń w oficjalnych modach, 6 w `mf3_spike` (5× `MF3-S002`, 1× `MF3-S003`).

### Nieustalone
- **N1. Jak w działającej grze odczytać listę aktywnych modów z wczytanego zapisu** (kolejność + `modParams`): parsowanie `.sav` (układ `GameModDesc` znany tylko z grubsza, offset `0x5d`, v605 jest wersją tego builda), przechwycenie bloku `+ Active mods:` (`0x32dc30`) albo odczyt struktury z pamięci. Do czasu rozstrzygnięcia `build_manifest` dostaje listę jako argument (`ActiveMod`).
- N2. Kształt `modParams` w zapisie i jego kanoniczna postać: kolektor przyjmuje je jako nieprzejrzyste bajty (`ActiveMod::params`) i skraca SHA-256; dostawca listy musi dać postać identyczną u wszystkich (dla zapisu o równym `save_sha256` wystarczą bajty z samego zapisu).
- N3. Czy lista `GameModDesc` w zapisie obejmuje DLC (`modSource`). Kolektor działa w obu przypadkach: wymienione DLC trafia do `dlcs`, nie do `mods`.
- N4. Logika `GalaxyUserProfileBackend::Impl::GetDlcMods` (RTTI `0x3e9a523`) nie jest w pełni ustalona (w `.exe` brak `IsDlcInstalled`); wczytanie zapisu bez DLC: nie ustalono (tylko odczyt, bez ruszania plików gry).
- N5. Czas liczenia skrótu przy starcie sesji dla dużych `content/` DLC nie był mierzony (pliki idą strumieniowo, bez limitu pamięci). Jeśli za wolno: skrót per pakiet w pamięci podręcznej po (ścieżka, rozmiar, czas modyfikacji); dopiero po pomiarze.
- N6. Test w grze (jedna sesja z innymi testami): czy skrót z dwóch instancji tej samej instalacji jest identyczny, i czy zmiana kolejności lub pliku daje `MOD_MISMATCH`.

## 5. Skaner modów (`tools/mod_scan`)

Statyczny, heurystyczny skan plików `*.lua` modów. **Ostrzeżenie przy starcie sesji, nie blokada** (decyzja koordynatora). Reguły:

| Id | Co | Symbole |
| :--- | :--- | :--- |
| `MF3-S001` | biblioteka `io` | `io`, `io.<x>`, `_G.io`, `_ENV.io`, `_G["io"]` |
| `MF3-S002` | `os` poza `time`/`clock`/`date` | `os.getenv`, `os.difftime`, `os.exit`, gołe `os` (alias) |
| `MF3-S003` | ładowanie kodu z plików | `loadfile`, `dofile`, `package.loadlib` |
| `MF3-S004` | pliki profilu użytkownika | `loadUserdata`, `saveUserdata`, `getAllUserdata` |

Pomija komentarze i napisy (też długie nawiasy `[==[ ]==]`). Nie widzi: aliasów (`local g = os.getenv`), zacienienia nazw lokalnych, kodu budowanego w czasie działania, plików `.tl` (uruchamiane są `.lua`). `os.time/clock/date` nie są zgłaszane, bo most ma je podmienić na czas gry (otwarta pozycja v1, część B promptu `reseed_counter`); do tego czasu wyniki tych funkcji mogą się rozjechać.

CLI: `mf3_mod_scan [--strict] <katalog|plik.lua>...`. Wyjście `ścieżka:linia:kol: warning MF3-S00x: opis [symbol]`; kod 0 mimo ostrzeżeń, `--strict` daje 1, błąd ścieżki/odczytu 2. Biblioteka: `mf3::modscan::scan_directory`, `scan_source`, `format_finding`.
