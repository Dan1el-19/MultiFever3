# `mod_set_sha256` v2: mody, kolejność, DLC

Dotyczy pola `mod_set_sha256` w handshake (`HELLO_REQ`). **Format ramki się nie zmienia** (nadal `u8[32]`); zmienia się tylko to, co trafia do skrótu. Czysta część (`core/modset/`) jest gotowa i przetestowana; zbieranie danych w grze (`game_bridge/`) jest otwarte, bo kilka faktów nie jest ustalonych (sekcja 4).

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
| SHA-256 | `ISha256` (BCrypt w `game_bridge/`, bez zmian) | istnieje |
| Zebranie manifestu (lista modów, kolejność, DLC, pliki, skróty plików) | `game_bridge/` (nowy moduł, przenośne `std::filesystem`, testowalne w CI) | **niezrobione** (sekcja 4) |
| Wpięcie skrótu do `HostHandshakeConfig` / `SessionConfig` | wołający dostaje `Hash256` z `mod_manifest_hash`; `core/net` i `net/` bez zmian | do zrobienia przy podpięciu |
| Ostrzeżenie skanera przy starcie sesji | `tools/mod_scan` (biblioteka `mf3::modscan`) wołana z mostu | narzędzie gotowe, podpięcie otwarte |

Stara funkcja `mod_set_hash` / `canonical_mod_set` / `ModFileEntry` w `core/net/handshake.*` (v1: posortowane pliki, bez kolejności i DLC) zostaje nietknięta i staje się nieużywana po podpięciu v2. Co z nią zrobić, decyduje agent prowadzący `net/` (prompt: `/mnt/project-files/modset/prompt_dla_agenta_net.md`).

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

### Ustalone (z notatek spike'a, build 40444, GOG)
- Trzy źródła w grze **[GRA]** (log `UpdateBaseFileSystemMods`): `BuiltInMods` (`<gra>\mods\release\<id>`), `DLC` (`<gra>\dlcs\<id>`), `UserMods` (`%APPDATA%\Transport Fever 3\mods\<folder>`). W GOG są dwa DLC: `urbangames_deluxe_upgrade_pack`, `urbangames_preorder_pack`.
- Id w systemie plików gry to `modId_revision` (np. `mf3_spike_1`, `urbangames_tycoon_1`); DLC i część wbudowanych bez przyrostka **[GRA]**.
- Pakiet ma `mod.json` (`modId`, `revision`, `severityAdd`, `severityRemove`, `visible`, `cosmetic`, skrypty `preRun/run/postRunScript`), `_metadata/modinfo.json`, `content/`; DLC dodatkowo `_content.json`, `maps/`, `tealdef/`, `texture_metadata_cache.lua`. Log: "Reading content cache from json for dir '.../content/'" **[GRA]**, więc `_content.json` to prawdopodobnie cache listy plików **[HIPOTEZA]**.
- Wykrywanie DLC w kodzie gry idzie przez backend GOG Galaxy (`GalaxyUserProfileBackend::GetDlcMods`, `UserProfile::RefreshMods`) **[STAT]**.
- Kolejność wierszy `new ModHubMod was installed` w logu **nie jest** kolejnością ładowania (wygląda na kolejność tablicy mieszającej) **[GRA, wniosek]**; nie używać jej jako kolejności.
- Sandbox Lua: `io`, `loadfile`, `dofile`, `package.loadlib` nie istnieją; `os` ma tylko `clock`, `date`, `difftime`, `getenv`, `time` **[GRA]** (`docs/spike_40444.md` sekcja 3). Skaner ostrzega mimo to (mod może być pisany pod inny build lub kod martwy).

### Nieustalone (potrzebne od lokalnego agenta: `/mnt/project-files/modset/prompt_dla_lokalnego_agenta.md`)
1. **Skąd brać listę aktywnych modów i ich kolejność w czasie gry**: plik (`settings.lua`? `profile.lua`? inny?), zapis gry, czy API Lua/natywne. Nie ma żadnej notatki o strukturze `settings.lua` w tym obszarze.
2. Czy **kolejność ładowania** w ogóle istnieje jako ustawienie gracza (lista z priorytetami) i czy trafia do zapisu gry (wtedy wspólny zapis mógłby ją nieść).
3. Co znaczy „aktywny” dla moda i dla DLC: sam fakt obecności folderu, wpis użytkownika, czy własność w GOG.
4. **Parametry modów** (`allModParams`): gdzie są i w jakim formacie (do `params_sha256`).
5. Które pliki pakietu liczyć (cała zawartość czy `mod.json` + `content/`; czy `_content.json` wystarcza zamiast skrótów każdego pliku; pliki generowane lokalnie, np. `texture_metadata_cache.lua`, mogą różnić się między maszynami).
6. Znaczenie `revision` (czy gra używa go jako wersji i czy różni się od `modId` suffix).

Dopóki 1-5 nie są ustalone, kolektor w `game_bridge/` nie powstaje (żadnego zgadywania ścieżek i formatów).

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
