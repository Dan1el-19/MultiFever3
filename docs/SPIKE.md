# MultiFever3 — spike na Windowsie (bez kodu projektu)

> Status: Faza 0, oczekuje na czystą instalację TF3 na Windowsie. Fakty z tego pliku są hipotezami do weryfikacji.

Cel: zebrać fakty, które przesądzą o zakresie v1. Nic nie modyfikujesz w grze poza jednorazowym moderem-sondą. Wyniki skopiuj do `<RE_DIR>\spike_out\` na Windowsie, a potem do `<katalog wyników na maszynie deweloperskiej>` (albo wklej w wątku projektu). Nie łącz się online, gra single-player.

Uwaga: nie sprawdziłem, czy EULA gry ogranicza reverse engineering. Sprawdź to, zanim zaczniesz część D.

## 0. Dane wejściowe
- Instalacja TF3: `<TF3_DIR>` (exe: `TransportFever3.exe`). Sklep: zalecana czysta instalacja przez klienta Steam; podaj sklep w wynikach.
- `Get-FileHash "<TF3_DIR>\TransportFever3.exe" -Algorithm SHA256` oraz wersja pliku (`(Get-Item "<TF3_DIR>\TransportFever3.exe").VersionInfo | fl`), numer buildu z gry.
- `Get-ChildItem "<TF3_DIR>" -Recurse -Filter *.dll | select FullName,Length` -> zapisz do `dlls.txt` (czy jest osobna DLL z Lua?).

## A. Przegląd tealdef (tylko czytanie)
1. `Get-ChildItem "<TF3_DIR>" -Recurse -Include *.d.tl,*.tl | select FullName > tealdef_files.txt`
2. Wyszukaj (zapisz wyniki, `Select-String -Path <pliki .d.tl> -Pattern ...`):
   - `sendCommand`, `make.*Cmd`, `cmd` w `api` (lista komend i sygnatury, callbacki);
   - `ModEntryPointExtension` i `react` (punkt UI);
   - `speed`, `pause`, `tick`, `time` (sterowanie prędkością/pauzą, odczyt ticku);
   - `save`, `load` (czy skrypt może zapisać/wczytać grę);
   - `getPlayer`, `PlayerOwned`, `company`, `money`, `balance`;
   - `io`, `os`, `socket`, `require`, `package`.
3. Zapisz listę zdarzeń i funkcji cyklu życia skryptu (np. `update`, obsługa zdarzeń, osobno game script i GUI) — nazwy wg tealdef, nie z pamięci.
4. Wypisz, co z API da się odczytać jako tanią sumę stanu (kasa, liczba encji, tick).

## B. Sonda Lua w grze (limity sandboxa)
Struktura moda: skopiuj prosty mod z folderu gry albo z Modding Manual (wiki.transportfever3.com; moje pobranie tej strony nie działało). Sondę wklej do game script i osobno do GUI script. Logi: `crash_dump/stdout.txt` (wg spec, niepotwierdzone) lub log wskazany w dokumentacji.

```lua
local function t(name, v) print("MF3PROBE", name, type(v)) end
t("io", io) t("os", os) t("package", package) t("debug", debug)
t("require", require) t("load", load) t("loadstring", loadstring)
t("string.dump", string.dump) t("api", api)
print("MF3PROBE global write", pcall(function() _G.mf3_global_test = 1 end))
local tops = {}
for k in pairs(api or {}) do tops[#tops + 1] = tostring(k) end
table.sort(tops)
print("MF3PROBE api keys", table.concat(tops, ","))
if api and api.cmd then
  local mt = getmetatable(api.cmd)
  print("MF3PROBE api.cmd metatable", type(mt))
  local orig = api.cmd.sendCommand
  print("MF3PROBE sendCommand", type(orig))
  local ok, e = pcall(function()
    api.cmd.sendCommand = function(...)
      print("MF3PROBE wrapped sendCommand")
      return orig(...)
    end
  end)
  print("MF3PROBE wrap api.cmd.sendCommand", ok, e)
end
print("MF3PROBE rnd", math.random(), math.random())
```
Po starcie postaw w grze budynek/tor i sprawdź w logu, czy pojawia się `wrapped sendCommand` (czy komendy z UI przechodzą przez owinięte `api.cmd`). Zanotuj, w którym stanie Lua (game/GUI) `api.cmd` istnieje.

## C. Determinizm `pairs()` i seed
Fakty ze źródeł Lua 5.2.4: seed to `makeseed` z `time(NULL)` oraz adresów (sterta, stos, funkcja), wpada w hash każdego krótkiego napisu. Wpływ na kolejność `pairs` to wniosek, nie zweryfikowany w `ltable.c`.
Wklej do game script i GUI script:
```lua
local keys = {}
for i = 1, 64 do keys[#keys + 1] = "k" .. (i * 7919 % 1000) end
local tbl = {}
for _, k in ipairs(keys) do tbl[k] = true end
local order = {}
for k in pairs(tbl) do order[#order + 1] = k end
print("MF3PROBE pairs_order", table.concat(order, ","))
```
- Uruchom grę 5 razy (restart procesu) i porównaj linię `pairs_order`.
- Uruchom 2 instancje równocześnie (jeśli gra pozwala) i porównaj.
- Wynik: identyczne we wszystkich uruchomieniach = seed prawdopodobnie ustalony przez grę (hook zbędny); różne = hook potrzebny.

## D. Ghidra (exe)
1. Skopiuj `<TF3_DIR>\TransportFever3.exe` do `<RE_DIR>\tf3\TransportFever3.exe`, pracuj na kopii.
2. Zainstaluj Ghidrę i wymagane JDK wg jej README (wersji nie narzucam). Nowy projekt, import pliku jako PE, język x86 64-bit LE, analiza z domyślnymi analizatorami. Zostaw włączony analizator RTTI (jest w Ghidrze; wsparcia dla PE x64 nie potwierdziłem w źródłach).
   Wariant headless (opcje potwierdzone w README 11.4): `analyzeHeadless <RE_DIR>\proj tf3 -import <RE_DIR>\tf3\TransportFever3.exe -overwrite`
3. RTTI: Search -> For Strings, filtr `.?AV`. Szukaj `.?AVEngine@ecs@@` i `.?AVComponentManager@ecs@@` (dekoracja MSVC). Brak jakichkolwiek `.?AV` = RTTI wyłączone (kluczowa informacja). Zapisz listę klas `ecs` (eksport tabeli do CSV). Po analizie sprawdź w Symbol Tree etykiety `vftable` i `RTTI_Complete_Object_Locator`.
4. Stringi asercji: Window -> Defined Strings, filtr `assert`, `.cpp`, `ecs`; eksport CSV z liczbą xrefów.
5. Lua: sprawdź `dlls.txt` (osobna DLL?); w exe wyszukaj stringi `Lua 5.2` i `bad argument #`. Zapisz, czy `lua_*` są w eksportach (Symbol Tree -> Exports) czy wkompilowane statycznie.
6. Importy matematyczne: Symbol Tree -> Imports, wyszukaj `sin`, `cos`, `exp`, `log`, `pow`, `time`, `_time64` i z jakiej DLL pochodzą; brak = CRT statycznie.
7. Seed: wypisz funkcje wołające `time`/`_time64` (xrefy). Jedna z nich może być `makeseed` z Lua; zanotuj, czy jest osobną funkcją (hook v1 wymaga wydzielonej funkcji).

## Co mi odesłać
`dlls.txt`, `tealdef_files.txt` i wyniki z A, logi z B i C (wszystkie linie `MF3PROBE`), CSV z D3-D4, odpowiedzi z D5-D7, hash i wersję exe. Na tej podstawie zdecyduję, czy interceptujemy komendy w Lua, czy natywnie, i napiszę listę celów runtime (nazwy RTTI/stringi/funkcje Lua, bez offsetów i AOB).
