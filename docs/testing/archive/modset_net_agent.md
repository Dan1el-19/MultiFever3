> ARCHIWUM (2026-12-01): prompt historyczny, jego treść weszła do `../session_prompt.md` albo test jest już wykonany. Ścieżki typu `spike/`, `os_time/`, `/mnt/project-files/` odnoszą się do dawnych plików projektu; odpowiedniki w repo: `docs/testing/mods/`, `docs/testing/archive/`.

# Prompt dla agenta prowadzącego `net/`: `mod_set_sha256` v2 (bez zmiany protokołu)

Repo: Dan1el-19/MultiFever3. PR z gałęzi `claude/project-thread-vmjtep` (`docs/MOD_SET.md`). Nic w `net/` ani w `core/net` nie zostało zmienione; poniżej tylko to, co możesz chcieć zrobić po swojej stronie.

## Stan
- Pole `mod_set_sha256` (`u8[32]`) w `HELLO_REQ`/`HostHandshakeConfig`/`SessionConfig` zostaje bez zmian: sieć porównuje tylko 32 bajty. Nowe jest to, co trafia do skrótu: kolejność ładowania modów, ich zawartość/wersje i aktywne DLC.
- Skrót liczy nowa czysta funkcja `mf3::core::mod_manifest_hash(ISha256&, const ModSetManifest&)` w `core/include/mf3/core/modset/mod_manifest.hpp` (nowy katalog `core/modset`, `core/net` nie ruszony). Wołający (most/mod) podaje gotowy `Hash256` do konfiguracji sesji.

## Do rozważenia po Twojej stronie (zmiany w `net/`/`core/net`)
1. Stara funkcja v1 `canonical_mod_set` / `mod_set_hash` / `ModFileEntry` w `core/net/handshake.*` (posortowane pliki, bez kolejności i DLC) po podpięciu v2 jest nieużywana i myląca. Zostawiłem ją bez zmian; usuń ją albo oznacz jako przestarzałą, jeśli Ci to pasuje (jej testy w `tests/core/test_handshake.cpp`, sekcja „mod set hash ignores order...").
2. `docs/PROTOCOL.md` sekcja 7, wiersz `mod_set_sha256`: zastąp definicję odnośnikiem do `docs/MOD_SET.md` (format kanoniczny v2). Wiersz „Format serializacji parametrów: [DO WERYFIKACJI]" zostaje otwarty (`params_sha256`, `docs/MOD_SET.md` sekcja 4).
3. Opcjonalnie (nie wymagane w v1): przy `MOD_MISMATCH` host mógłby odesłać klientowi nazwy rozjeżdżających się paczek. Dziś diagnostyka różnic idzie tylko do logów lokalnych; wymagałoby to nowego pola w `HELLO_REJECT` i podbicia numeru protokołu. Nie rób tego bez decyzji koordynatora.

Wszystko poza punktami 1-3 jest po stronie `core/modset` i `game_bridge`.
