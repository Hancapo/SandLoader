# Experimental Enhanced Mods tab

On the supported Enhanced executable, SandLoader adds a **Mods** tab after Settings in the Story Mode pause menu. It lists the packages discovered at startup and shows their name, version, author, types, description, startup state and optional image.

## Using it

- Each mod occupies one row, with its package state shown on the right (On/Off).
- Click the row or press Enter / controller accept to toggle it. Highlighting only changes the details.
- `Applying...` indicates a queued change (see [Live package toggles](live-packages.md)).
- Packages the live engine cannot switch ("Restart required: ...") are switched for the next launch instead (see [Restart-only packages](live-packages.md#restart-only-packages)). `On (restart)` / `Off (restart)` marks a saved choice that differs from the running game.
- `Unavailable` means the package is invalid, has no game files, the native check failed, or another change is in progress.
- The details identify unsupported files and report build, apply, save or recovery failures.
- Loose overrides without `mod.json` still load but do not become catalog entries.

## How it works

- It uses GTA's existing Info page movie and a separate native handler for mouse/controller scrolling.
- Menu definitions are extended after XML parsing; no `pausemenu.xml` or game archive is overwritten.
- A native image hook accepts only SandLoader's generated image IDs and supplies game-owned Scaleform images.
- Local previews use Windows Imaging Component decoding, fit within 512x256 without stretching, and retain transparency. Encoded files must be at most 16 MiB, at most 8192 pixels per dimension, and at most 32 million source pixels. Missing or invalid previews show a placeholder.
- Only the most recently requested preview is cached in SandLoader's CPU memory; Scaleform owns the displayed image's lifetime.

## Supported build

The current profile requires `GTA5_Enhanced.exe` with SHA-256

```
69da07ff67d05e9ded11289e597e8b8dc5855b0a429c085f37d148dc267cb2c5
```

and matching native function bytes. Unsupported builds, late initialization and incompatible menu templates skip the tab with a `MODS UI` diagnostic; archive patching is independent of it. `MODS UI` log records cover registration, population, selection, preview decoding/binding and description scroll resets.

## Status

The native tab, package metadata and preview rendering are confirmed in game on the supported build, including normal navigation, tab switching and reopening. Release and Debug host suites pass. Extended descriptions and image edge cases have automated coverage; individual controller/stress scenarios have not been separately tested in game.
