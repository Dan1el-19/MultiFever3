# Compatibility with other mods

Status: policy and placeholder. The lists below are filled in after the first release, as reports and tests accumulate. Entries need a game build and a mod version; an entry without a test is marked as reported or untested.

## Policy

- **Other multiplayer mods are not supported.** MultiFever3 must not be installed or activated together with another multiplayer mod (for example MPFever, TPF3-MP). The main-menu integration replaces a recipe that only one mod can own (`docs/research/menu_ui_mods.md` §5.3, §6), so the result of combining them is undefined. The planned behaviour is a clear message instead of a silent failure.
- Mods that only add content or in-game interface are expected to work, subject to the mod-set rules of the session (`docs/MOD_SET.md`, `docs/research/mod_sync.md`).

## Use in the lobby

The lobby of the main-menu tile (`docs/research/menu_tile.md`) has a **Detected mods** screen (D-110). It is reached from the host page (after a save was checked) and from the lobby, and lists the mods of the save in play with one status per mod:

| Status | Meaning |
| :--- | :--- |
| compatible | an entry below records the mod as working for the game build and mod version |
| untested | not in the list, or listed only for another game build or mod version |
| broken | an entry records the mod as not working, or the mod is another multiplayer mod (unsupported by policy) |

Built-in game mods, DLCs and MultiFever3's own mods carry no status and are only counted. Statuses are informational and never block starting a session; "untested" does not mean "broken".

**Other multiplayer mods.** If a known multiplayer mod is installed or is part of the save, the home, host, join and lobby pages show a message that the combination is not supported. The message does not block the session. Detection is by mod id (revision suffix and case ignored), so a fork that keeps the id of the original is detected and a renamed fork is not.

### Data format and maintenance

The source of truth is `docs/compat/compatibility.json`. `tools/gen_compat_data.py` generates from it both the tables below (between the `compat:*` markers; do not edit them by hand) and `mod/mf3_menu/content/mf3_menu_compat_data.lua`, which the mod ships. CI fails when a generated file is out of date (`python3 -I tools/gen_compat_data.py --check`, run by the Python tests).

| Field | Meaning |
| :--- | :--- |
| `multiplayer_mods[].id` | mod id without the revision suffix (`mpfever` matches `mpfever_1`), lower case |
| `entries[].id`, `name` | mod id without suffix, display name |
| `entries[].status` | `compatible` or `broken` (`untested` is the absence of an entry) |
| `entries[].version` | optional exact mod version; the version of an installed mod is not read yet, so an entry with a version stays "untested" until it is |
| `entries[].build_min`, `build_max` | optional inclusive game build range; the lobby is told the running build through `env.game_build`, so an entry with a range stays "untested" until the game build is supplied |
| `entries[].note`, `issue`, `source` | text shown for a broken mod; known issue (listed in the third table, status unchanged); where the finding comes from |

To add a finding: edit the JSON, run the generator, commit all three files.

**Not verified in the game.** The list of installed mods comes from `ModRep:getInstalledMods()` (tealdef, probe M6 pending); if the call is unavailable only the mods of the save are checked. The game build is not read by the menu layer yet.

## Incompatible

<!-- compat:incompatible:begin -->
| Mod | Version | Game build | Effect | Source |
| :--- | :--- | :--- | :--- | :--- |
| MPFever (`mpfever`, any revision) and forks | any | any | unsupported combination (other multiplayer mod) | policy |
| TPF3-MP (`tpf3mp`, any revision) and forks | any | any | unsupported combination (other multiplayer mod) | policy |
<!-- compat:incompatible:end -->

## Compatible

<!-- compat:compatible:begin -->
| Mod | Version | Game build | Notes | Source |
| :--- | :--- | :--- | :--- | :--- |
| (none recorded yet) | | | | |
<!-- compat:compatible:end -->

## Known issues with specific mods

<!-- compat:issues:begin -->
| Mod | Version | Game build | Issue | Source |
| :--- | :--- | :--- | :--- | :--- |
| (none recorded yet) | | | | |
<!-- compat:issues:end -->
