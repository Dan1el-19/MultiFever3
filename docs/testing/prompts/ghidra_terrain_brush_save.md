# Prompt dla lokalnej sesji Ghidry: czyszczenie TerrainTileBrush w obsłudze zapisu

Stan: 2026-12-05. Wklejasz blok poniżej lokalnemu agentowi (Windows, Ghidra 12.2 + JDK 25, kopia `TransportFever3.exe` build 40444, tylko odczyt). Wynik wraca do repo jako notatka RE `docs/re_notes/terrain_brush_save_40444.md` (osobna gałąź, bez zmian kodu). Indeks i zasady wspólne: [`README.md`](README.md).

## Po co

`docs/AUTOSAVE_DESIGN.md` i `prior_art_mpfever_feverlink.md` §3.9: obsługa zapisu gry usuwa **puste komponenty `TerrainTileBrush`**, więc zapis zmienia świat **tej gry, która zapisuje** (MPFever NOP-uje to wywołanie [ICH KOD]). Dwie gry zapisujące w różnych chwilach mają potem różne światy (rozjazd sum). Autozapis P1 (wszyscy zapisują ten sam tick, D-84) to omija, ale zapis ręczny i P0 (typ 13 lokalnie) nie. Do ustalenia w 40444: wywołanie, które to robi, i czy bezpiecznie je pominąć.

## Kotwice (nie adresy)

- Nazwa komponentu `TerrainTileBrush` (RTTI, stringi); komponenty zapisywane przy `GameSave`/`SaveGame` (stringi asercji z "Save", `app.saveGame`, `IsCurrentlySaving`, `CGameUI::AutoSave`).
- Wywołanie usunięcia komponentu (`RemoveComponent` na pustych) w pętli po komponentach tego typu.

## Kryterium "gotowe"

Jedno wskazane wywołanie do pominięcia z metodą runtime (dokładnie jeden wynik) i kontraktem, albo jawne "nie ustalono" z listą sprawdzonych kandydatów; odpowiedź, czy zapis ręczny i autozapis dzielą funkcję.

## Prompt (do wklejenia)

```
Pracujesz na KOPII TransportFever3.exe, build 40444 (GOG), w Ghidrze 12.2, tylko odczyt. Nie uruchamiaj gry, nie modyfikuj exe. Komunikacja po polsku, krótko, bez wstępów. Fakty oznaczaj: [STAT] (z dekompilacji/asemblera), [HIPOTEZA], [DO WERYFIKACJI], "nie ustalono" (z opisem, co sprawdziłeś). Nie zgaduj. Kontekst: repo Dan1el-19/MultiFever3, docs/spike_40444.md §7-9 (jak odnajdywaliśmy cele), docs/re_notes/prior_art_mpfever_feverlink.md (opis mechanizmów MPFever jako MAPA, ich adresy dotyczą innych buildów; z FeverLink3 i SwiftFever nic nie przenoś).
Zasady naszego repo: żadnych twardych adresów, offsetów i AOB w kodzie; cele opisujemy stringami asercji, nazwami RTTI, importami i kształtem funkcji, rozwiązywanymi w runtime, a każdy krok metody musi dać DOKŁADNIE JEDEN wynik w exe (inaczej fail-closed). RVA podajesz tylko jako dokumentację builda 40444.
Wynik: jeden plik Markdown docs/re_notes/terrain_brush_save_40444.md w stylu docs/re_notes/command_layer_40444.md: tabela "pytanie / wynik / oznaczenie", sekcja "Metoda odnalezienia celu w runtime" (krok po kroku, bez RVA w kodzie), sekcja "Kontrakt" (co jest argumentem i wynikiem, co się podmienia, ile bajtów nadpisuje hook, czy są relokacje rip-relative), sekcja "Nie ustalono". Bez bajtów exe i dużych fragmentów dekompilacji (krótkie cytaty kształtu funkcji wystarczą). Gałąź: nowa od main, tylko ten plik; PR z krótkim opisem po polsku. NIE pisz kodu hooka.

1. Funkcja obsługi zapisu (ścieżka `GameSave` i autozapisu): sygnatura, wątek, kolejność kroków; czy zapis ręczny, autozapis (`UI::CGameUI::AutoSave`) i `app.saveGame` przechodzą przez **tę samą** funkcję.
2. Gdzie dokładnie jest czyszczenie `TerrainTileBrush`: funkcja, pętla po komponentach, warunek "pusty", wywołanie usuwające. Co to usuwanie zmienia w świecie (komponenty, nie encje? bufor terenu?) i czy cokolwiek w symulacji zależy od obecności pustych komponentów.
3. Czy czyszczenie jest też przy wczytaniu lub w innych miejscach (np. przy końcu modyfikacji silnika); czy ma inne skutki uboczne w tej samej funkcji (inne czyszczenia, które też zmieniają świat zapisującego).
4. Kontrakt pominięcia: jedno wywołanie/skok do pominięcia (MidHook z `rip` za instrukcją albo NOP, ile bajtów, relokacje), co jest argumentem i wynikiem, czy pominięcie zostawia zapis poprawnym (plik większy? asercja na wczytaniu?) **[DO WERYFIKACJI w grze]**.
5. Metoda odnalezienia celu po stringu/RTTI `TerrainTileBrush` i kształcie funkcji, **dokładnie jeden wynik**; zachowanie, gdy kandydatów jest 0 lub >1 (fail-closed).
6. Czy ma to znaczenie dla P1 (wszyscy zapisują ten sam tick): odpowiedz z kodu, czy czyszczenie jest deterministyczne dla identycznego stanu.
```
