# CLAUDE.md

Najpierw przeczytaj stan projektu, potem zasady (oba pliki są importowane poniżej):

@PROGRESS.md
@docs/STATUS.md
@AGENTS.md

Dalej: `ENTRY.md` (mapa modułów), `docs/DECISIONS.md` (rejestr decyzji), `docs/testing/README.md` (plan testów w grze).

## Claude Code

- Rozmawiasz z właścicielem (Daniel) **po polsku, krótko i bezpośrednio**, bez wstępów i emotikon.
- **Repozytorium jest publiczne: dokumentacja, komentarze w kodzie, commity, tytuły i opisy PR oraz komentarze na GitHubie są po angielsku, w neutralnym, profesjonalnym tonie, bez zwracania się do właściciela** (`AGENTS.md` §6). Stan projektu prowadź w `PROGRESS.md`.
- Nie zgaduj faktów o binarce gry (oznaczaj [STAT]/[GRA]/[HIPOTEZA]); wersje i licencje zewnętrznych narzędzi sprawdzaj w aktualnych źródłach.
- Po merge PR, wyniku testu w grze lub nowej decyzji zaktualizuj `docs/STATUS.md` i `docs/DECISIONS.md` w tym samym PR.
