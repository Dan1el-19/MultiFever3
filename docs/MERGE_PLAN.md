# Plan scalenia stosu PR do `main`

Stan na **2026-12-05**. `main` = `bf79c25` (PR 34). Dokument opisuje, **jak** scalić stos; samego merge nie wykonuje nikt bez słowa Daniela (D-14, D-15). Konflikty poniżej sprawdzone `git merge` na świeżych kopiach gałęzi z 2026-12-05 (bez rozwiązywania; nie ma kompilacji `game_bridge/` na Linuksie, więc rozwiązania wymagają CI Windows).

## 1. Graf PR

| PR | Baza <- gałąź | Zawiera |
| :--- | :--- | :--- |
| 19 | `main` <- `claude/project-thread-rnqozp` | deterministyczne `os.*` (D-50) |
| 26 | `main` <- `fix/reseed-second-world` | getter `GameTime` tylko w `Update` |
| 25 | `main` <- `feat/lua-cmd-bridge` | **treść PR 19** (commity 19 scalone do tej gałęzi; dwa ostatnie commity 19, `ffd59c6` i `6f2334c`, mają w 25 odpowiedniki o innych haszach, więc 19 nie jest przodkiem 25) + most C++-Lua + poprawki po testach 2026-12-03 |
| 24 | `feat/lua-cmd-bridge` <- `feat/save-provider-bridge` | `ISaveProvider`, PR 28-33 (scalone do tej gałęzi) |
| 37 | `feat/save-provider-bridge` <- `claude/auto-mods-resync-debug-...` | `resync_debug`, PR 38-45 (scalone do tej gałęzi) |
| 35 | `main` <- `docs/testy-w-grze-2026-12-04` | wyniki testów 2026-12-04 |
| 36 | `docs/testy-w-grze-2026-12-04` <- `claude/auto-fixes-...` | poprawki `mf3_auto` |

Zależności: 25 ⊃ 19, 24 ⊃ 25, 37 ⊃ 24 (kolejne gałęzie zawierają poprzednie). 35 i 36 nie są w stosie 37.

## 2. Zasada: merge commit, nie squash

Gałęzie stosu zawierają commity poprzednich. **Squash** 19, 25 albo 24 zmienia hasze, a następne PR niosą stare commity: git zobaczy je jako zmiany tej samej treści w innych commitach i rośnie ryzyko konfliktów. Dla PR 19, 25, 24, 37: **"Create a merge commit"**. Dla 26, 35, 36 (osobne, krótkie) squash jest bezpieczny.

## 3. Kolejność i oczekiwane konflikty

| # | Merge | Oczekiwany wynik | Uwagi |
| :--- | :--- | :--- | :--- |
| 1 | PR 19 -> `main` | czysto | |
| 2 | PR 26 -> `main` | **konflikt**: `game_bridge/src/command_log.cpp` (8 miejsc), `ENTRY.md` (1) | PR 26 i PR 19 (oraz 25 ⊃ 19) zmieniają ten sam getter `GameTime`; konflikt jest też w odwrotnej kolejności (26 przed 19) i po całym stosie 25/24/37. Rozwiązać **raz**: w gałęzi PR 26 zrobić `git merge main` po kroku 1, rozwiązać, poczekać na CI Windows, dopiero potem scalić. **[HIPOTEZA]**: poprawki z 19/25 (`f13ef25`, `6f2334c`) i z 26 usuwają ten sam crash różnymi drogami; po rozwiązaniu sprawdzić, czy 26 jest jeszcze potrzebny (STATUS: oba warianty przeszły 3 przeładowania w grze) |
| 3 | PR 25 -> `main` | czysto bez 26; po rozwiązaniu 26 **nie sprawdzono** | po kroku 2 uruchomić `git merge-tree --write-tree main origin/feat/lua-cmd-bridge` przed merge |
| 4 | zmień bazę PR 24 | patrz §4 | |
| 5 | PR 24 -> `main` | czysto (po kroku 3) | sprawdzone: 25, 24, 37 po kolei na `main` + 19 = czysto |
| 6 | zmień bazę PR 37, PR 37 -> `main` | czysto (po kroku 5) | gałąź PR 37 z `main` `bf79c25`: czysto |
| 7 | PR 35 -> `main` | **konflikt**: `docs/STATUS.md` | dokumentacja; zachować STATUS ze stosu i dopisać wyniki 2026-12-04 z PR 35 |
| 8 | PR 36 -> (po 35) `main` | **konflikt**: `docs/STATUS.md`, `docs/DECISIONS.md`, `tools/auto/scenarios/{A3_world_exit,B_desync,B_exit,B_resync,B_session}.json` | PR 36 i PR 37 zmieniają mody w scenariuszach (zakres częściowo ten sam); wziąć wersję ze stosu 37 i dołożyć tylko to, czego nie ma (`crashdump`, `Invoke-Gh`, SKIP w `mf3_auto.ps1` scalają się czysto) |

Kroki 7-8 można zrobić **przed** stosem (35 i 36 są niezależne od kodu): wtedy konflikt `STATUS.md` i scenariuszy przechodzi na PR 19-37. Rekomendacja: po stosie, bo STATUS i tak trzeba w nim przeliczyć.

## 4. Zmiana bazy PR po merge poprzedniego

Gałąź scalonego PR zostaje (wątki nie usuwają gałęzi, proxy zwraca 403), więc GitHub **nie** przepnie bazy zależnego PR sam:

```bash
# po kroku 3 (PR 25 w main): PR 24 celuje w main
gh api -X PATCH repos/Dan1el-19/MultiFever3/pulls/24 -f base=main
# po kroku 5 (PR 24 w main): PR 37 celuje w main
gh api -X PATCH repos/Dan1el-19/MultiFever3/pulls/37 -f base=main
# po zmianie bazy: stan zgodności i CI
gh api repos/Dan1el-19/MultiFever3/pulls/24 --jq '{base: .base.ref, mergeable: .mergeable, state: .mergeable_state}'
```

Merge kolejnego PR dopiero po zielonym CI na nowej bazie. Merge z konsoli: `gh api -X PUT repos/Dan1el-19/MultiFever3/pulls/<N>/merge -f merge_method=merge` (dla 26, 35, 36: `squash`).

## 5. Testy w grze przed merge

Build do testów: gałąź PR 37 (D-15). Plan: `docs/testing/README.md`, automatyzacja: `docs/testing/AUTOMATION.md`. **Stan: nic z poniższego poza `discover`/`smoke` nie przeszło na buildzie stosu** (STATUS §4.1).

**Przed merge do `main` (blokujące, rekomendacja):**

| Test | Co dowodzi | Dotyczy PR |
| :--- | :--- | :--- |
| `mf3_auto run discover`, `run smoke` | automatyzacja i start gry działają | 34 (zrobione), po stosie powtórzyć |
| czas w Lua (IV, mod `mf3_ostime`, `reseed=1`), 3 przeładowania zapisu | brak crasha `getenv` i drugiego świata | 19, 26 |
| `EntitySetName` w obie strony (most komend) | wykonanie cudzej komendy | 25 (zrobione 2026-12-03, powtórzyć na stosie) |
| `A3` | zmiana świata zamyka sesję i port | 29 w 24 |
| `B_session` (B1, B2, B7, B8) | stan po starcie sesji, pauza i prędkość przez sieć, zapis w sesji | 30, 29 w 24 |
| `B_resync`, `B_desync` | ręczny i automatyczny resync | 31 w 24 |
| `B_exit` | czyste zamknięcie po zmianie świata | 29 w 24 |
| `mf3_dev restore` po testach | gra wraca do stanu wyjściowego | wszystkie |

**Nieblokujące (funkcje domyślnie wyłączone; wynik FAIL zapisać w STATUS i DECISIONS, nie wstrzymuje merge):**

| Test | Dotyczy | Włączane kluczem |
| :--- | :--- | :--- |
| `A1`, `A2` (sondy) | 32 | `probe_alloc=1`, `probe_gametime=1` |
| B3 budowa (typ 52), dwa przebiegi `stage_match=thread|latest` | 33, 43 | `lua_bridge=1`, `stage_match` |
| autozapis P1, kryteria 1-7 (`docs/testing/autosave_p1.md`) | 45 | `autosave=1` |
| hashe handshake'u (N6: zgodne, niezgodne, `sync_verify=0`) | 44 | `sync=host/join`; `sync_verify` jest domyślnie włączone, ale tylko w trybach sesji |
| UI minimalne (część C, `mod/mf3_ui_1`) | 42 | mod włączony w grze |
| dwa niepuste `commands_<pid>.log` | 38 | `log_commands=1` |

Uzasadnienie podziału: blokujące to ścieżki, które działają u każdego, kto zainstaluje DLL z `sync=` albo `reseed=1`; nieblokujące są za kluczami w `config.txt` i brak konfigu = bez zmiany zachowania (D-05). Podział jest rekomendacją, nie decyzją Daniela.

## 6. Po każdym merge

1. Zielone CI na `main` (wszystkie joby z `.github/workflows/ci.yml`).
2. `docs/STATUS.md`: przenieś PR z §3 do §2, popraw "Stan na" i `main = <sha>`; `docs/DECISIONS.md`, jeśli zapadła decyzja (AGENTS.md §5 pkt 8).
3. `python3 -I tools/check_docs.py` (job CI `docs`): odnośniki, `ENTRY.md`, unikalność D-xx.
4. Zmiana bazy kolejnego PR (§4).

## 7. Czego nie robić

- Nie usuwać gałęzi stosu przed zakończeniem kroku 6 (potrzebne do `merge-tree` i do przepięcia baz).
- Nie `git push --force` na gałęzie PR; konflikt rozwiązywać merge'em `main` do gałęzi.
- Nie włączać `sync_intercept=1` na hoście przed testem `B_session` na buildzie ze stosu (D-56).
