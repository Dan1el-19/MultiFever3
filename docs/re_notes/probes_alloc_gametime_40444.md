# Sondy PR 32 w grze: alokator IPC i licznik w `GameTimeChanged` (build 40444)

Test 2026-12-04, artefakt CI PR 32 (`b5c3a3f`, run 47325523340), scenariusze `A1` i `A2` z `tools/mf3_auto.ps1`, kopia zapisu, wyjście bez zapisu. Opis sond: `docs/testing/probes_alloc_gametime.md` (na gałęzi PR 32). Godziny w UTC. Oznaczenia: **[GRA]**, **[STAT]**, **[HIPOTEZA]**.

## 1. Sonda A (alokator): nie włączyła się, brak wyniku

[GRA] `bridge.log`:

```
12:22:26Z os.getenv IPC ACTIVE: os.getenv rva=0x304f800 sites=1
12:22:26Z alloc probe DISABLED: os.getenv site is not a direct call (bad value)
```

- Linii `alloc probe RESULT` i `case=` nie ma. Pytanie o stertę zostaje otwarte.
- [STAT, nie sprawdzone poprawką] `activate_os_getenv_ipc` (`game_bridge/src/os_hooks.cpp`) zakłada i włącza MidHook na instrukcji `call` w `os.getenv`; `game_bridge/src/alloc_probe.cpp` (ok. l. 247) czyta ten sam bajt dopiero potem i oczekuje `0xE8`.
- [GRA] Mod `mf3_allocprobe`: 16 razy `ping ok` (16 stanów Lua), odpowiedzi `ERR:unknown_route`; `gs_guiUpdate DONE calls=1500 ok=0 bad=9000 missing=0`; `gs_update` nie doszło do `DONE`, bo wywołania rozkładają się na wiele stanów, a każdy ma własny licznik. Oczekiwane dwie linie `DONE` mogą więc być nieosiągalne także po poprawce.
- [GRA] Obserwacja uboczna, nie zastępuje `RESULT`: odpowiedzi 17-znakowe (ponad próg 15) wróciły tysiące razy bez awarii.

## 2. Sonda B (licznik w `GameTimeChanged`): liczby

Scenariusz: 60 s 1x, 20 s 2x, 20 s 4x, 30 s pauzy, ponowne wczytanie w tym samym procesie, 1x. Prędkości zmieniał sterownik przez `api.cmd`, nie UI. Podsumowania są narastające; wątek 14140 to pierwszy świat, 15012 drugi.

### 2.1. Ostatnie przed ponownym wczytaniem (w pauzie)

Liczby hooka obejmują wszystko przed pauzą (w pauzie hook milczy), liczby `Update` także część pauzy.

```
12:28:16Z GameTimeChanged: calls=1814 unreadable=0 span_ms=110980 rate_per_s=16.34 gap_us_min/avg/max=58/61213/10586583 threads(tid:calls)=14140:1814 other_threads=0
12:28:16Z GameTimeChanged counters: updateCount back/same/+1/more=201/303/1309/0 tickCount back/same/+1/more=201/303/1309/0 ticks_grew_while_updates_stood=0
12:28:16Z Update: calls=1043 unreadable=0 span_ms=137971 rate_per_s=7.55 gap_us_min/avg/max=1646/132410/10587457 threads(tid:calls)=14140:1043 other_threads=0
12:28:16Z Update counters: updateCount back/same/+1/more=0/136/906/0 tickCount back/same/+1/more=0/0/1042/0 ticks_grew_while_updates_stood=136
12:28:16Z hook minus last Update (updateCount) <=-2/-1/0/+1/>=+2: 403/504/906/0/0
12:28:16Z last hook before an Update minus that Update (updateCount) <=-2/-1/0/+1/>=+2: 0/908/0/0/0
12:28:16Z engine in the hook equals the Update's: 403 of 1814 calls; engine changes=504
```

### 2.2. Po drugim wczytaniu (koniec)

```
12:29:36Z GameTimeChanged: calls=2487 unreadable=0 span_ms=218372 rate_per_s=11.38 gap_us_min/avg/max=58/87840/35300532 threads(tid:calls)=14140:1814,15012:673 other_threads=0
12:29:36Z GameTimeChanged counters: updateCount back/same/+1/more=202/639/1645/0 tickCount back/same/+1/more=202/639/1645/0 ticks_grew_while_updates_stood=0
12:29:36Z Update: calls=1394 unreadable=0 span_ms=218371 rate_per_s=6.38 gap_us_min/avg/max=1646/156763/10587457 threads(tid:calls)=14140:1057,15012:337 other_threads=0
12:29:36Z Update counters: updateCount back/same/+1/more=1/150/1242/0 tickCount back/same/+1/more=1/0/1392/0 ticks_grew_while_updates_stood=150
12:29:36Z hook minus last Update (updateCount) <=-2/-1/0/+1/>=+2: 404/840/1242/0/0
12:29:36Z last hook before an Update minus that Update (updateCount) <=-2/-1/0/+1/>=+2: 0/1245/0/0/0
12:29:36Z engine in the hook equals the Update's: 403 of 2487 calls; engine changes=841
```

### 2.3. Częstość (różnice między podsumowaniami co 10 s)

| Okres | Wywołań hooka na 10 s | Wywołań `Update` na 10 s |
| :--- | :--- | :--- |
| 1x | 100 | 50 |
| 2x | 200 | 100 |
| 4x | 400 | 200 |
| pauza | 0 | 50 |
| 1x po drugim wczytaniu | 100 | 50 |

## 3. Odpowiedzi na pytania sondy

| Pytanie | Odpowiedź |
| :--- | :--- |
| Jak często woła się `GameTimeChanged` | [GRA] dwa razy częściej niż `Update`, proporcjonalnie do prędkości; w pauzie wcale |
| Z jakich wątków | [GRA] jeden w każdym świecie, ten sam co `Update` |
| Czy w hooku `updateCount` jest już zwiększony | **Nie rozstrzygnięto.** Hook czyta na przemian dwa obiekty (§3.1), więc rozkłady mieszają je ze sobą i tabela "Jak czytać" nie daje się zastosować |
| Czy `engine` z `CGameTime` (+8) to ten sam wskaźnik co w `Update` | **Niepotwierdzone**: równy w 403 z 2487 wywołań, w drugim świecie ani razu |
| `unreadable` | [GRA] 0 w hooku i w `Update` |
| Drugie wczytanie w jednym procesie | [GRA] bez awarii (`reseed=0`) |

### 3.1. Dwa obiekty

- [GRA] Pierwsze linie `gametime hook n=` idą parami z tą samą wartością licznika (`vs_last_update` raz -1, raz +0), a wskaźnik `engine` przeskakuje między dwiema wartościami w każdym świecie.
- [GRA] Kubełek -1 w "hook minus last Update" odpowiada liczbie zmian `engine` (504 przy `changes=504`, 840 przy `changes=841`), a kubełek <=-2 liczbie "engine equals the Update's" (403 przy 403, 404 przy 403).
- [HIPOTEZA] To dwa obiekty `CGameTime`, każdy wołany raz na krok. Nie sprawdzone osobną sondą.

## 4. Co dalej

1. Sonda A: odczytać bajt `call` przed założeniem MidHooka (albo wziąć adres z danych aktywacji IPC), a w modzie liczyć `DONE` tak, żeby nie zależało od liczby stanów Lua.
2. Sonda B: statystyki osobno dla każdego wskaźnika `engine`; dopiero wtedy pytanie o moment zwiększenia licznika ma odpowiedź.
3. Do tego czasu poprawek licznika i odpowiedzi IPC nie opierać na założeniach z `mpfever_blockers_40444.md` §1, §4, §5.
