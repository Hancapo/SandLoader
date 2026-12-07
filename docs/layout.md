# On-disk layout

Everything except the ASI, its INI and its log lives in a `SandLoader` folder (like the RDR2 edition's `SandLoader/Mods` and `SandLoader/cache`).

- `<base>` is the folder of `SandLoader.asi` and `SandLoader.ini` (`State::module_dir`).
- `<game>` is the folder of the game executable (`State::root`).

Normally the ASI sits in the game folder, so both are `GAME`:

| Path | Relative to | Contents |
| --- | --- | --- |
| `GAME/SandLoader.asi`, `SandLoader.ini` | `<base>` | the loader and its settings |
| `GAME/SandLoader.log`, `SandLoader.1.log` | `<base>` | current and previous log |
| `GAME/SandLoader.keys/` | `<game>` | explicit key overrides (see [Crypto material](crypto.md)) |
| `GAME/SandLoader/mods/` | `<game>/SandLoader/mods` | packages and loose files |
| `GAME/SandLoader/SandLoaderConvert.dll` | `<base>/SandLoader` | optional conversion bridge |
| `GAME/SandLoader/cache/` | `<base>/SandLoader/cache` | the patch directory: `rpf.cache`, `rpf.cache.new`, `dlclist.xml`, `gameconfig.xml`, `buildcache/`, `loosedlc/`, `rebuilt/`, `.w` probe |
| `GAME/SandLoader/cache/live/<pid>-<tick>/` | `<base>` | live package sessions |
| `GAME/SandLoader/SandLoaderCheck.exe`, `licenses/`, `install.json`, `backup/` | `<base>` | written by `install.ps1` only |

Mods are relative to the game folder because their paths mirror the game's. Everything the loader generates or loads besides the game is relative to the ASI's folder, like the INI and the log. With the ASI installed outside the game folder, those live in `<that folder>/SandLoader`.

## How the paths are resolved

- The paths are defined once in `include/sandloader/layout.hpp` (`layout::mods`, `cache`, `live`, `converter`).
- `select_patch_directory` takes `<base>/SandLoader/cache`, or `%LOCALAPPDATA%/SandLoader/cache` when the first one fails its `.w` write probe (`patch_directory_candidates`).
- `discover(mods)` derives the game folder (`Discovery::game_root`, default INI) as the parent of `SandLoader` when `mods` is `<game>/SandLoader/mods` (`layout::game_of_mods`), otherwise as the parent of `mods`.
- A live generation builds into `cache/live/<pid>-<tick>/<n>`, so its own `rpf.cache` lands in `cache/live/<pid>-<tick>/<n>/SandLoader/cache`. Its build cache, loose DLC and rebuilt archives are the startup ones.

## Migrating from the earlier layout

Earlier versions kept their files beside the game. Nothing is moved or deleted automatically:

- `GAME/mods` is no longer read; it is also OpenIV's mods folder. While it holds at least one file and `SandLoader/mods` holds none (missing or empty), startup logs one `WARN SL199` (`layout::stranded_mods`), SandLoaderCheck reports the same text as a warning (`old_mods_root` in `--json`) and `install.ps1` warns too.
- `<base>/.tmp`, `<base>/SandLoader.live` and `%LOCALAPPDATA%/looseloader/.tmp` are no longer used. The first launch after the update rebuilds the patched cache, the build cache and the loose DLC archives in `SandLoader/cache`. The startup cleanup still collects stale sessions in the old `SandLoader.live` and removes that folder once it is empty; `install.ps1 -Uninstall -Purge` removes the rest of the old locations.
- `SandLoaderConvert.dll` directly beside the ASI is no longer loaded (`SL197` "missing" names the new path); the installer warns about a copy left there.
- `install.ps1` installs `SandLoaderCheck.exe` and the license texts into `SandLoader/` and keeps its record and new backups in `SandLoader/install.json` and `SandLoader/backup/`. It still reads an old `SandLoader.install.json` (and its `SandLoader.backup/` entries), removes files an earlier version installed beside the game when they are unchanged, and replaces the old record.
- Key files from an older override folder should be moved to `GAME_ROOT/SandLoader.keys`.
