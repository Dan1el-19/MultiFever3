# Compatibility with other mods

Status: policy and placeholder. The lists below are filled in after the first release, as reports and tests accumulate. Entries need a game build and a mod version; an entry without a test is marked as reported or untested.

## Policy

- **Other multiplayer mods are not supported.** MultiFever3 must not be installed or activated together with another multiplayer mod (for example MPFever, TPF3-MP). The main-menu integration replaces a recipe that only one mod can own (`docs/research/menu_ui_mods.md` §5.3, §6), so the result of combining them is undefined. The planned behaviour is a clear message instead of a silent failure.
- Mods that only add content or in-game interface are expected to work, subject to the mod-set rules of the session (`docs/MOD_SET.md`, `docs/research/mod_sync.md`).

## Use in the lobby (requirement)

The lobby of the main-menu tile (`docs/research/menu_tile.md`) shows a screen of the detected mods (the active mod list of the selected save and the mods found on each player's PC) with one status per mod:

| Status | Meaning |
| :--- | :--- |
| compatible | recorded as working for the game build and mod version |
| untested | not in the list, or only for another version or build |
| broken | recorded as not working, or unsupported by policy (for example another multiplayer mod) |

The status comes from this list, so the list needs a machine-readable form that the mod ships and reads (format, location and update path are to be designed; **[HYPOTHESIS]**: a versioned JSON file in the mod, keyed by mod id with version and game-build ranges, generated from or kept in step with the tables below). Statuses are informational and do not block starting a session unless the policy above says so. No implementation exists yet (`PROGRESS.md` task 12).

## Incompatible

| Mod | Version | Game build | Effect | Source |
| :--- | :--- | :--- | :--- | :--- |
| Other multiplayer mods (MPFever, TPF3-MP and forks) | any | any | unsupported combination | policy |

## Compatible

| Mod | Version | Game build | Notes | Source |
| :--- | :--- | :--- | :--- | :--- |
| (none recorded yet) | | | | |

## Known issues with specific mods

| Mod | Version | Game build | Issue | Source |
| :--- | :--- | :--- | :--- | :--- |
| (none recorded yet) | | | | |
