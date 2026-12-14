# Prompty dla lokalnej sesji z Ghidrą (build 40444)

Stan: 2026-12-13 (prompty 9-12 po angielsku, notatki też po angielsku). Każdy plik to jeden samodzielny prompt (blok do wklejenia lokalnemu agentowi: Windows, Ghidra 12.2 + JDK 25, KOPIA `TransportFever3.exe`, tylko odczyt) i jeden plik wynikowy w `docs/re_notes/`. Prompty są niezależne, ale ich kolejność ma sens: pierwsze trzy to rdzeń determinizmu v1.

| # | Prompt | Pytanie w jednym zdaniu | Wynik (nowy plik) | Zależność |
| :--- | :--- | :--- | :--- | :--- |
| 1 | [`ghidra_steps_for_batch.md`](ghidra_steps_for_batch.md) | Gdzie w funkcji kroku symulacji jest jedyny odczyt prędkości, który można podmienić na liczbę kroków | `stepping_40444.md` | blokuje krokowanie i P1 autozapisu |
| 2 | [`ghidra_loop_state_ptr.md`](ghidra_loop_state_ptr.md) | Hook pętli symulacji: wskaźnik stanu gry, dwa obiekty `CGameTime`, sygnał końca świata | `sim_loop_state_40444.md` | zwykle ta sama funkcja co 1: zrobić w jednej sesji |
| 3 | [`ghidra_thread_pools.md`](ghidra_thread_pools.md) | Jak sprowadzić skrypty i zwierzęta do jednego wątku roboczego (ryzyko 3, STATUS §5) | `thread_pools_40444.md` | niezależny |
| 4 | [`ghidra_free_id_queue.md`](ghidra_free_id_queue.md) | Kolejka wolnych ID encji (`deque`): gdzie dokładanie, jak posortować (ryzyko 2, STATUS §5) | `free_id_queue_40444.md` | niezależny |
| 5 | [`ghidra_terrain_brush_save.md`](ghidra_terrain_brush_save.md) | Wywołanie czyszczenia `TerrainTileBrush` w obsłudze zapisu | `terrain_brush_save_40444.md` | potrzebne dla P0/zapisu ręcznego (`docs/AUTOSAVE_DESIGN.md`) |
| 6 | [`ghidra_entity_exists.md`](ghidra_entity_exists.md) | `EntityExists`/`HasComponent` (asercja `ModuleBuilder.cpp:268`) i cienki getter `GameTime` | `entity_exists_40444.md` | niezależny, mały |
| 7 | [`ghidra_getlocaltime.md`](ghidra_getlocaltime.md) | Źródło czasu w `api.util.getLocalTime` (nie objęte hookami PR 19) | `getlocaltime_40444.md` | niezależny, mały |
| 8 | [`ghidra_game_autosave.md`](ghidra_game_autosave.md) | `UI::CGameUI::AutoSave`: stan zapisu `IsCurrentlySaving`, lambda ukończenia, cel hooka, który wyłącza autozapis gry (D-104) | `game_autosave_40444.md` | niezależny, mały; zastępuje timer hosta z D-104 |
| 9 | [`ghidra_build_script_form.md`](ghidra_build_script_form.md) | Jakie reguły stosuje `scripting::Convert` do `SimpleProposal` (id, konfiguracje węzłów, `map_util.h:22`) | `build_script_form_40444.md` | zastępuje próbowanie wariantów odtwarzania (D-120, D-121); faza 2: agent od razu wdraża poprawkę w osobnym szkicu PR, jeśli notatka da fakty |
| 10 | [`ghidra_build_native_forms.md`](ghidra_build_native_forms.md) | Konwersja konstrukcji na część uliczną, propozycja wyburzenia, kontrole komendy pomijane w `makeProposalData`, pola `context` | `build_native_forms_40444.md` | po 9 albo w tej samej sesji; zastępuje odmowny przebieg próbny i usuwanie duplikatów (D-121, D-140); faza 2 jak w 9 (w tej samej sesji jeden PR) |
| 11 | [`ghidra_entity_id_sources.md`](ghidra_entity_id_sources.md) | Co zużywa id encji (symulacja, podgląd narzędzi, oktree) i czy po sortowaniu D-98 i krokowaniu ciąg id jest równy u obu graczy | `entity_id_sources_40444.md` | rozszerza `free_id_queue_40444.md`; rozstrzyga, czy D-119 i D-135 można cofnąć |
| 12 | [`ghidra_build_cost.md`](ghidra_build_cost.md) | Jak silnik wycenia budowę i zwrot za wyburzenie, co z tego niesie komenda | `build_cost_40444.md` | zastępuje księgowanie różnicy kosztu (D-123, D-126, D-153) |
| 13 | [`ghidra_scripting_send_event.md`](ghidra_scripting_send_event.md) | Typ C++ pola `param` komendy `ScriptingSendEvent` (typ 27), konwersja z Lua i wszystkie ścieżki, które ją tworzą (D-167) | `scripting_send_event_40444.md` | niezależny, mały; pozwoli kodować typ 27 bez przechwytu Lua |
| 14 | [`ghidra_game_speed.md`](ghidra_game_speed.md) | `GameSpeedHelper`, `clampSpeedup` i `getEstimatedMaximumGameSpeed`: skąd spadki 4x na 2x i potok 23 komend `GameSetSpeed` na sekundę (PR 124) | `game_speed_40444.md` | część exe jest w `tick_step_40444.md` §6; rozstrzyga, czy `mf3_speed_clamp` jest właściwą naprawą |
| 15 | [`ghidra_tick_step.md`](ghidra_tick_step.md) | Czy założenia krokowania pod tick (D-161) trzymają się w exe: kolejka `CommandList::Add`/`Swap`, ścieżka pauzy, użycie liczby kroków w `GameSim::Step`, `CalcGuiFrameTime` | `tick_step_40444.md` + komentarz w PR D-161 | przed pierwszym testem `det_tick_step` w grze |
| 16 | [`ghidra_tick_step_followup.md`](ghidra_tick_step_followup.md) | Runda 2 dla D-161: kotwice i sygnatura `GetTickCount`, odczyt `tickCount` z Lua, `CalcGuiFrameTime` z `forceFixed`, argumenty `Swap`, skutki pominięcia `GameSim::Step` w partii | sekcja w `tick_step_40444.md` + komentarz w PR 130 | po 15, przed pierwszym testem `det_tick_step` w grze |

## Zasady wspólne (są też w każdym bloku do wklejenia)

- Tylko odczyt kopii exe; gry nie uruchamiać (weryfikacja w grze to osobny krok po notatce).
- Żadnych twardych adresów, offsetów i AOB w kodzie (`AGENTS.md` §2.3): cele opisuje się stringami asercji, nazwami RTTI, importami i kształtem funkcji, a każdy krok metody musi dać **dokładnie jeden** wynik (inaczej fail-closed). RVA wolno podać wyłącznie jako dokumentację builda 40444 w notatce.
- Clean-room (`AGENTS.md` §1): opisy mechanizmów MPFever z `docs/re_notes/prior_art_mpfever_feverlink.md` i `mpfever_blockers_40444.md` są mapą "czego szukać" (ich adresy dotyczą innych buildów); z FeverLink3 i SwiftFever nic nie przenosić.
- Oznaczenia: **[STAT]** (dekompilacja/asembler), **[HIPOTEZA]**, **[DO WERYFIKACJI]**, "nie ustalono" (z opisem, co sprawdzono). Bez zgadywania.
- Notatka: tabela "pytanie / wynik / oznaczenie", sekcja "Metoda odnalezienia celu w runtime" (krok po kroku, wzór: `docs/spike_40444.md` §9), sekcja "Kontrakt" (czego dotyczy hook/łatka, co jest argumentem i wynikiem), sekcja "Nie ustalono". Bez bajtów exe i dużych fragmentów dekompilacji.
- Gałąź: nowa od `main`, tylko ten jeden plik, PR z krótkim opisem po polsku. Kodu hooków nie pisać.

## Co potem (bez Ghidry)

Po każdej notatce: cel w `symbol_resolver` + test na atrapie obrazu, hook za osobnym kluczem w `config.txt` (domyślnie WYŁĄCZONY, fail-closed), wpis w `ENTRY.md`, `docs/STATUS.md`, decyzja w `docs/DECISIONS.md`. Test w grze dopiero po tym.
