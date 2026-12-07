# Named mod packages

Mods live in `GAME/SandLoader/mods` (below: `mods`). A direct child of `mods` containing `mod.json` is a package. Its game files use paths relative to the game directory, without an extra `content`/`files` directory:

```
SandLoader/mods/My Graphics Mod/mod.json
SandLoader/mods/My Graphics Mod/resources/preview.png
SandLoader/mods/My Graphics Mod/update/update.rpf/common/data/visualsettings.dat
```

## mod.json

Copy `config/mod.example.json` to the package's `mod.json` and edit it:

```json
{
  "schemaVersion": 1,
  "name": "My Graphics Mod",
  "version": "1.0.0",
  "author": "Author Name",
  "description": "Updated lighting and weather.",
  "image": "resources/preview.png",
  "types": ["graphics", "weather"]
}
```

- `name` defaults to the folder name; the other descriptive fields are optional.
- Manifests are limited to 1 MiB and 32 nesting levels. `name`/`version`/`author` allow 256 UTF-8 bytes each, `description` 16384, and `types` up to 32 tags of 64 bytes.
- `schemaVersion` defaults to 1; unknown versions disable that package.
- `types` are descriptive tags, not loader switches. Unknown fields are ignored.
- Images must be local files inside `resources/` with no absolute path or `..` component. Missing or invalid images use a menu placeholder; they do not disable gameplay content.
- `mod.json` and the package's entire `resources/` tree are never game overrides.
- Invalid manifests disable and exclude the package; they cannot fall through into the loose-file scan.
- Directory/file links and reparse points are skipped.

## Per-mod settings

User choices live in `SandLoader.ini` beside `SandLoader.asi`, not in `mod.json`:

```ini
[Mod:My Graphics Mod]
Enabled=1
Priority=100
```

- Use the folder name after `Mod:`, even if the manifest's display name changes. Renaming the folder changes its key.
- For non-ASCII section names, save the INI as UTF-16 LE with a BOM (Windows INI format).
- Defaults are `Enabled=1` and `Priority=100`.
- `Priority` accepts signed decimal integers; higher values win. Equal priorities are ordered by case-insensitive ASCII folder name, with the later name winning.
- `Enabled` accepts `1`/`0`, `true`/`false`, `yes`/`no` or `on`/`off` (case-insensitive).
- Invalid settings disable the affected package and produce a diagnostic.
- `VisualSettingsEnabled`, written by earlier versions, is ignored: a package's `visualsettings.dat` follows `Enabled` like its other files. Startup logs `SL108` once per section that still has it, SandLoaderCheck reports a "no longer used" note, and the INI is not rewritten except that a Mods tab save of `Enabled` removes the key from that package's section.

## Loader settings

Loader settings use the same switch syntax. Invalid values log `SL090` and keep the default instead of silently becoming 0; `SL001` records the effective settings:

```ini
[Experimental]
LoadingScreenProgress=1   ; default 0 when the key is absent
[Log]
Level=info                ; info or debug
[Loader]
LooseDlc=1                ; default 1: pack unpacked DLC packs
ConvertLegacyAssets=1     ; default 1: convert Legacy resources on Enhanced (SandLoaderConvert.dll)
RebuildOpenArchives=1     ; default 1: rebuild OPEN/mis-keyed packed archives with NG tables on
                          ; Enhanced; 0 serves them as they are
[Cache]
Persistent=1              ; default 1: keep the persistent build cache
```

See [Loose DLC packs](loose-dlc.md), [Legacy asset conversion](conversion.md), [Packed archives rebuilt for Enhanced](enhanced-rebuild.md), [Detailed logging](logging.md) and the [persistent build cache](packaging.md#persistent-build-cache).

If `SandLoader.ini` is missing, a default copy of `config/SandLoader.ini` is written beside the ASI (`SL002`); an existing file is never rewritten at startup.

## Loose files and conflicts

- Existing game-relative files directly under `mods` remain usable at priority 0.
- When there are no package manifests, loose-only discovery and patch semantics are used.
- With packages, exact duplicate targets are resolved before construction so losing payloads and TOC edits cannot survive. `CONFLICT` log entries name the winner and loser; `MOD` entries record metadata and settings.

## Whole archives and nesting

- A higher-priority whole RPF hides lower-priority overrides inside it.
- Higher-priority inner overrides compose on the selected whole RPF, including nested archives.
- Nested whole replacements are folded into parent reads; root whole redirects are tracked so their additional patches are applied.
- Package DLCs participate in automatic registration, including when no loose update override exists.
- Legacy resources inside packages are converted like loose ones. `handling.meta` merging is not supported; it is replaced as a whole file.

## Composition

- Package composition is atomic: any archive/cache build failure publishes no package-mode patches or generated cache, and whole redirects fall back to stock. Failures are logged; no stock files are written.
- Enhanced package composition requires a readable `rpf.cache`.
- Missing parent directories are created inside the package archive view.
- When the expanded TOC exceeds physical table space, Enhanced uses a matched cache table with sufficient room and preserves the physical directory layout, updating existing-file entries in both tables. Without a matching cache table or sufficient table room, the build is rejected.
- Modified nested archives are assembled in memory, so large replacements can increase startup memory usage.

Restart GTA after changing mods or priorities, unless the change is covered by one of the experimental live paths (see [Live package toggles](live-packages.md)).
