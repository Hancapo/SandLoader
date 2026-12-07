# Experimental live package toggles

Selecting a package row in the [Mods tab](mods-tab.md) queues a whole-package transaction for supported visual files:

- `visualsettings`, timecycles/modifiers, weather and particle settings, time, fire, water tuning, SSAO/HBAO, player-switch settings, lens flares, lightning, cloud keyframes/hats and `v_clouds.rpf`.
- The startup logo changes future reads; it does not replay during gameplay.

Every package override must map to a captured consumer. Other live paths:

- replacements of existing simple YMAPs and of the YTD/YDR/YDD their entities use: [Live map switching](live-maps.md);
- replaced existing YBNs: [Live collision switching](live-collisions.md);
- new and edited MLO interiors: [Live interior switching](live-interiors.md);
- DLC map change-set packs: [Live DLC map switching](live-dlc-maps.md).

All other uncovered files require a restart. Ordinary startup YMAP/YTYP resource patching is supported without asset conversion.

## Building and checking a generation

Selecting a row builds the next package generation on a worker, using the normal priority, whole-RPF masking and patch-builder rules. Active native mount order determines fallback to lower overrides or stock archives.

The initial visualsettings table is checked once, at the first render-done callback, against the `visualsettings.dat` the native mounts resolve in the running generation (`update.rpf`, `update2.rpf`, `common.rpf`: whatever GTA itself would open), parsed with GTA's line rules (a CR ends the line). If it does not match, `ERROR LIVE visualsettings: ...` is logged and only packages that change `visualsettings.dat` become restart-only ("Restart required: `<file>`: live visualsettings switching is unavailable (...)"); other visual files, maps, interiors and restart-only saves keep working.

Native settings are checked against their resolved baseline. Invalid packages, changed native layouts or incompatible content reject the live change.

## Applying

At the render-done callback the loader waits for streaming and asynchronous XML work, suspends cloud commands, retires affected resources, publishes immutable file routes and reloads settings/cloud models.

- A failed apply or configuration save restores the previous generation.
- Recovery and finalization are retried across frames; pending native state is retained.
- The UI mutex is not held during native package work. Existing open file devices remain alive.

Only after all consumers accept the change is `[Mod:<folder>] Enabled` saved in `SandLoader.ini` (a staged copy, verified, then replaced atomically; any obsolete `VisualSettingsEnabled` key in that section is dropped). Priority, metadata and file edits require a restart.

## Restart-only packages

When the capability check reports "Restart required: `<file>`" or "Restart required: unpacked DLC pack `<pack>`", selecting the row only saves the flipped `Enabled` through the same atomic write, on the next render-done callback.

- The running game and the mounted generation are not touched, and later live switches of other packages keep this package's running state.
- The row shows the saved choice as `On (restart)` / `Off (restart)` and the details say "Takes effect after restarting the game" plus the reason.
- Selecting again saves the running state back and clears the marker.
- Each save logs `SL109` ("applies after restart" or "matches the running game").
- If `SandLoader.ini` cannot be written, `WARN SL198` is logged, the previous choice stays saved and shown, and the details carry the error.
- Invalid packages, packages without game files, a failed native check or an unsupported build stay `Unavailable`.

Host tests cover the saved state, the marker, reverting and a locked INI; in-game confirmation is pending.

## Live sessions and cleanup

Generated session artifacts are under `SandLoader/cache/live/<pid>-<tick>` beside the ASI (`layout::live`). Each session holds `<pid>-<tick>/session.lock` open.

At startup, after patches are published, sessions are removed when their process has exited, or when the PID now belongs to a process created after the session (PID reuse) and the lock is not held. The current process, other running game instances, unreadable owners and locked sessions are kept.

Deletion never enters junctions, symbolic links or other reparse points; they are deleted as links. A live folder that is itself a link is not cleaned (`SL391`). The same cleanup runs over the old `<base>/SandLoader.live`, which is then removed when empty (and not a link).

## Logging and status

`LIVE package` and `LIVE FILE` log lines cover capability, build, routes, apply, save and recovery. The Release build passes the host tests and resolves all 41 installed VisualV targets ON/OFF; actual native off/on execution still requires in-game validation.
