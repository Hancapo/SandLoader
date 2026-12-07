# Release package, installer and checker

## Release package

`./build.ps1 -Package` stages `dist/SandLoader-GTAV/`, laid out like the game folder:

- `SandLoader.asi`, `SandLoader.ini`
- `SandLoader/SandLoaderCheck.exe`, an empty `SandLoader/mods/`
- `SandLoader/licenses/` for zlib, Zopfli, miniz, MinHook and nlohmann/json
- the end-user guide `config/README.txt` as `README.txt`
- `examples/My Graphics Mod/mod.json`
- `install.ps1`
- `manifest.json`: version, SHA-256, size and game-relative install target of every file

It then zips it to `dist/SandLoader-GTAV-<version>.zip`.

When the conversion bridge was built, `SandLoader/SandLoaderConvert.dll` is an extra manifest entry (kind `"converter"`, `"optional": true`) and `SandLoader/licenses/` gains `fivefury.txt` (FiveFury.NET, Unlicense) and `commonfury.txt` (CommonFury, MIT). The build directory keeps `SandLoaderConvert.dll` beside `SandLoader.asi`; only the package moves it.

The zip is the end-user download. It holds only `SandLoader.asi`, `SandLoader.ini`, `SandLoader/SandLoaderConvert.dll` (when built), an empty `SandLoader/mods/`, `README.txt` and `examples/`. The installer, `manifest.json`, `SandLoaderCheck.exe` and the license texts stay in the staged folder.

## Installer

From the staged folder:

```powershell
./install.ps1 [-GameDir <folder>] [-WhatIf]            # install (backs up replaced files)
./install.ps1 [-GameDir <folder>] -Uninstall [-Purge]   # remove, restoring backups
```

- Refuses to run while the game is running.
- Verifies every copied file against `manifest.json`.
- Never overwrites an existing `SandLoader.ini`.
- Creates `SandLoader/mods`.
- Records its files and backups (`SandLoader/backup/<timestamp>/`) in `SandLoader/install.json`.
- `-Purge` also removes `SandLoader.log`, `SandLoader.1.log`, `SandLoader/cache` (with live sessions), the `%LOCALAPPDATA%/SandLoader/cache` fallback and the old locations (the SandLoader files in `.tmp`, `SandLoader.live`, and the SandLoader files in `%LOCALAPPDATA%/looseloader/.tmp`). It never removes `SandLoader/mods`, `GAME/mods` or `SandLoader.keys`.
- The bridge is installed and uninstalled like any other manifest file. A package without it leaves an earlier installed copy in place (the loader checks its ABI).

See [On-disk layout](layout.md) for how upgrades from the earlier layout are handled.

## SandLoaderCheck

```
SandLoader/SandLoaderCheck.exe [game_dir] [--ini path] [--json] [--deep]
```

Runs discovery outside the game. Without `game_dir` it uses the current folder, or the folder above it when started inside the game's `SandLoader` folder. It reports:

- the executable (supported build: `GTA5_Enhanced.exe` 1.0.1158.16);
- INI problems;
- mods with enabled state and priority, conflicts and their winner;
- how many mod files need Legacy to Enhanced conversion or an edition check, by extension (`conversion.by_kind`); YBN/YMAP/YTYP/YNV/YND are also counted in `conversion.used_as_is_without_bridge` and warned about when the bridge is missing or the setting is off;
- whether `SandLoader/SandLoaderConvert.dll` is installed;
- mods left in the old `GAME/mods` (the `SL199` warning);
- unpacked DLC packs with file/nested-archive counts and warnings (see [Loose DLC packs](loose-dlc.md));
- archives it would rebuild or withhold for Enhanced (`rebuilt_archives` in `--json`; see [Packed archives rebuilt for Enhanced](enhanced-rebuild.md)).

With `--deep` it also checks whether each overridden archive/entry resolves and runs a trial patch build in a temporary folder. That build also converts files, packs unpacked DLC packs and rebuilds archives, reading (never writing) the game's build cache in `SandLoader/cache` (or the `%LOCALAPPDATA%` fallback when only that one has one), and reports each failure.

Exit codes: `0` ok, `1` warnings, `2` errors, `3` could not run. It writes nothing inside the game folder.

## Persistent build cache

`[Cache] Persistent=1` (default) keeps prepared override entries (deflated and, for NG entries, encrypted) in `<patch directory>/buildcache`, i.e. `SandLoader/cache/buildcache` beside `SandLoader/cache/rpf.cache`.

- A file-identity store (`digests.v1`: path, size, write/change time, file ID, USN to SHA-256) avoids rehashing unchanged files.
- Entries are keyed by that digest plus every output-shaping parameter (codec settings, stock entry padding/NG flag, NG name and key-material digest, mode, cache format).
- Entries are checksummed and written by temporary file plus rename; damaged entries are rebuilt.
- The log gets one `SL200` summary line (hits, misses, time saved); `SL201` means disabled, `SL29x` are problems.
- Live mod toggles in the native menu use the same cache, so re-enabling a mod reuses its entries.
- Legacy asset conversion results are entries of the same store (counted in `SL200` as well).
