# Experimental Enhanced loading-screen progress

## Enabling it

Copy both `build/Release/SandLoader.asi` and `build/Release/SandLoader.ini` beside the game executable (mods go in `GAME/SandLoader/mods`). The supplied INI enables it:

```ini
[Experimental]
LoadingScreenProgress=1
```

Set it to `0` (or `off`) to disable the experiment. The key defaults to 0 when absent, but a missing INI is recreated from the supplied one, which enables it. Restart GTA after changes.

## What it shows

The experiment temporarily replaces GTA's native initialization, main-menu or Story loading-spinner text with current SandLoader activity.

During patch construction:

```
SandLoader: Patching 7/48: update/update.rpf/common/data/clouds.xml
```

Additions and cache publication have separate stage messages. The count is the patch-input ordinal, including attempted/skipped inputs, not a percentage of GTA loading or of every streamed asset. Long display labels are truncated; the normal log retains full paths.

After construction, reads that actually receive replacement payload bytes publish:

```
SandLoader: Patching gta5.meta
```

- Only the filename is displayed.
- Each distinct mod path is queued in observed read order, including reads before the native UI appears; repeated chunks of the same file do not create duplicate entries.
- The UI displays each name for 250 ms while the same loading screen remains active. Bursts are queued rather than sampled, so the displayed sequence can lag behind the actual I/O.
- When the queue drains, GTA's next text update takes over; SandLoader does not restore "Entering Story Mode" on an idle timer.
- A genuine context/movie change or replacement control discards the remaining queue immediately.
- No game work is delayed to keep the screen visible.
- Unchanged data, TOC-only patches, whole-file redirects and reads bypassing the overlay are not reported.

## How it works

- It uses the native loading UI, not an external overlay. It does not force a loading screen to appear or delay patching. If patches finish before that screen initializes, build-stage text is not shown; subsequent archive reads can still appear.
- A genuine native loading label must be observed after hook installation (`LOADING_SOCIAL_CLUB`, `LOADING_MAINMENU_L` or `LOADING_SPLAYER_L`).
- The worker only publishes text; game UI calls run on the classic loading renderer or Enhanced's feed/artwork movie renderer.
- Build-stage completion restores its observed label if it still owns it; runtime file sequences yield to GTA as described above.
- Suspension pauses the sequence; online/join/invite controls revoke ownership.

## Supported build

Only Enhanced 1.0.1158.16 with executable SHA-256

```
69da07ff67d05e9ded11289e597e8b8dc5855b0a429c085f37d148dc267cb2c5
```

is supported. Five complete runtime functions must also match verified capture hashes. Missing configuration, mismatched code or hook failure disables the feature while patch loading continues. No executable file on disk is modified. Four MinHook hooks remain installed until process exit. Text is only submitted on an observed, eligible native loading screen.

## Logging and status

`SandLoader.log` records `UI native progress enabled`, `UI first render` for each render path, the first twelve `UI observed label` events, `UI native text submitted` and `UI patch building finished`. `UI first patched file read` distinguishes runtime read activity from construction.

In the last recorded run, building finished at 19.14 seconds, before rendering began at 23.63 seconds and labels at 27.83 seconds; neither render hook ran during construction. Archive and short filename text were confirmed in game; the queued sequence still needs a game test.
