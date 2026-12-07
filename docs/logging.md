# Detailed logging

## Log file

`SandLoader.log` is written beside `SandLoader.asi`, in the same folder as `SandLoader.ini` and the `SandLoader` folder with the cache (not beside the game executable when the ASI lives elsewhere). Each start moves the previous `SandLoader.log` to `SandLoader.1.log`, replacing the older one, and begins a fresh file; one previous session is kept.

- Lines record UTC time, milliseconds since loader startup, process and thread ID, a level (`INFO`, `DEBUG`, `WARN`, `ERROR`) and, for important events, a stable code.
- They go through a persistent handle, serialized across loader threads, and are mirrored to `OutputDebugString`.
- If the file cannot be opened, the debugger output reports the Windows error. If the old log cannot be moved, the new session is appended to it (`SL095`).

The first line (`SL000`) records the loader version, executable path, file version, a 12-digit SHA-256 prefix and whether it is the supported Enhanced build (1.0.1158.16). The executable is hashed once per process on the worker thread and reused by the native menu, loading text and live toggles; lines produced before the hash is known are held in memory and written right after `SL000`.

## Levels

```ini
[Log]
Level=info    ; info (default) or debug
```

- `info` keeps the log short: settings, per-mod lines, summaries, warnings and errors.
- `debug` adds the per-record lines: `DISCOVERY` records, redirect order, watched archives and DLC candidates; `CRYPTO` steps; `OVERRIDE`/`NESTED`/`REBUILD`/`ADDITION`/`SPAN`/`PACKAGE`/`XML`/`CACHE` lookup and build details; `HOOK`/`MODULE` import patching; and the `ROUTE`/`OPEN`/`HANDLE`/`WAIT`/`READ` runtime events.

Key bytes, decoded tables and full command lines are never logged.

## Log codes

Codes ending in 9x mark a problem. Codes are stable; the text after them may change. Lines without a code are informational detail.

### Startup and settings

| Code | Meaning |
| --- | --- |
| SL000 | session start and executable identity |
| SL001 | effective settings |
| SL002 | default `SandLoader.ini` created |
| SL090 | invalid setting, default used |
| SL091 | default INI could not be written |
| SL092 | unsupported `GTA5_Enhanced.exe` build |
| SL093 | executable could not be hashed |
| SL094 | log file unavailable |
| SL095 | previous log could not be rotated |

### Discovery, build and conversion

| Code | Meaning |
| --- | --- |
| SL100 | startup summary (patches, mods, timing) |
| SL101 | one line per mod |
| SL102 | priority conflict resolved |
| SL103 | discovery summary |
| SL104 | unpacked DLC pack found (files, mods) |
| SL105 | unpacked DLC pack built/reused |
| SL106 | Legacy resource converted |
| SL107 | conversion summary (cache hits, bridge) |
| SL108 | obsolete `VisualSettingsEnabled` ignored |
| SL109 | restart-only `Enabled` saved (Mods tab) |
| SL110 | unpacked DLC pack requested/opened by the game (once per pack) |
| SL111 | unpacked DLC pack maps registered in game (slot/hidden/interior per YMAP) |
| SL190 | initialization failed |
| SL191 | package composition rejected |
| SL192 | discovery diagnostic |
| SL193 | build diagnostic |
| SL194 | unpacked DLC sanity warning |
| SL195 | unpacked DLC pack skipped |
| SL196 | resource conversion failed |
| SL197 | conversion bridge missing/unusable (YBN/YMAP/YTYP/YNV/YND then used as they are) |
| SL198 | restart-only `Enabled` could not be saved |
| SL199 | mods left in the old `GAME/mods` |

### Build cache and live sessions

| Code | Meaning |
| --- | --- |
| SL200 | build cache summary (hits, misses) |
| SL201 | build cache disabled |
| SL290-SL293 | build cache problem |
| SL300 | live session cleanup summary |
| SL301 | session removed (debug) |
| SL302 | session kept and why (debug) |
| SL390 | cleanup delete failed |
| SL391 | live folder is a link, not cleaned |
| SL392 | cleanup aborted |
| SL393 | session lock unavailable |

### Archives rebuilt for Enhanced

| Code | Meaning |
| --- | --- |
| SL500 | packed archive rebuilt/reused with NG tables for Enhanced (reason, counts) |
| SL501 | rebuilt archive requested by the game (once per archive) |
| SL590 | archive withheld: it needed rebuilding for Enhanced and could not be rebuilt |

Other `SL5xx` codes are reserved.

### Live maps

| Code | Meaning |
| --- | --- |
| SL400 | live map guards matched (armed) |
| SL401 | map capability per file (debug) |
| SL402 | live map switch requested/prepared |
| SL403 | maps unloaded, archive rebound |
| SL404 | live map switch applied |
| SL405 | live map rollback completed |
| SL490 | live maps disabled: guard mismatch (map files stay restart-only) |
| SL491 | map package switches only after a restart (found at switch time) |
| SL492 | live map switch failed or timed out; rolling back (SL405 when done) |

### Live collisions

| Code | Meaning |
| --- | --- |
| SL430 | live collision guards matched (edited existing `.ybn` switch live) |
| SL431 | collisions of a rebound archive classified (count, changed, MLO sources); interior copies and the interiors the switch waits for |
| SL432 | collision slots ignored (box flag bit 2; loaded count, interior copies) |
| SL433 | collision slots drained; rebinding in this callback |
| SL434 | collision ignore bits restored (only those SandLoader set and nobody cleared) |
| SL435 | previously loaded collisions reloaded |
| SL436 | collision rollback completed |
| SL438 | live collision switching disabled: guard mismatch (changed `.ybn` restart-only, unchanged wait-only) |

### Live interiors

| Code | Meaning |
| --- | --- |
| SL410 | live interior guards matched, level-init hook armed |
| SL411 | live interior package classified at startup (live or reason); pack served script-managed (debug), or a disabled pack not mounted because live interiors are unavailable |
| SL412 | level init / map change set requested an enabled interior map |
| SL413 | live interior switch requested (pending while something blocks) |
| SL414 | live interior switched on/off |
| SL415 | previous interior state restored |
| SL416 | stock interior edit: interiors waited for, entity sets switched/restored |
| SL417 | interior proxy pool: gameconfig reservation (build) and capacity/used (switch) |
| SL418 | an interior map's visibility disagrees with its mod (script, replay or change set) |
| SL493 | live interiors disabled: unsupported build, guard mismatch or hook failure |
| SL494 | interior package switches only after a restart (found at switch time: ownership, slots, proxy pool) |
| SL495 | live interior switch failed or timed out; restoring (SL415 when done) |
| SL496 | level-init activation skipped a package (missing slot, flag or proxy; it stays hidden) |

### Live DLC maps

| Code | Meaning |
| --- | --- |
| SL420 | live DLC map guards matched, change-set hooks armed (packs, disabled count, proxies reserved) |
| SL421 | DLC map package classified at startup (sets, maps, live or reason); gameconfig proxy reservation; or a disabled pack not mounted because live DLC map switching is unavailable |
| SL422 | the game's session init / map group / replay playback kept a disabled pack's change set off |
| SL423 | live DLC map switch requested; waiting (and why); proxy pool capacity/used |
| SL424 | one change set applied/reverted (with the time the main thread was blocked) |
| SL425 | DLC map pack switched on/off (verified, published); streaming settled, spinner off |
| SL426 | previous DLC map state restored (or switch withdrawn before anything changed) |
| SL428 | busy spinner shown for a DLC map switch |
| SL429 | a DLC map pack's applied change sets disagree with its `Enabled` state (replay, script, failed restore) |
| SL497 | live DLC map switching disabled: unsupported build, guard mismatch or hook failure |
| SL498 | DLC map package switches only after a restart (found at switch time), streaming still busy after the switch, or a map/interior state observed after the switch differs from the expectation |
| SL499 | live DLC map switch failed or timed out; restoring (SL426 when done) |

## Runtime event sampling

Runtime route, handle, read, read-bypass and wait events are debug lines.

- Each category keeps its first 200 events per session, then samples at most one event per five seconds with a cumulative event number, so later streaming activity remains visible.
- Read bypasses (including failed and pending reads) have their own allowance.
- Sampling is driven by calls; silence does not prove a thread is idle or healthy.
- `EXIT` summarizes observed event totals at either level.

Filesystem source/destination paths are encoded as UTF-8; existing normalized discovery keys retain their original encoding. Embedded line breaks are flattened so one event stays on one line. Logging preserves `GetLastError`; formatting/sink exceptions and disk-write failures do not stop patching. Debug logging adds startup/file-I/O overhead and is not proof of in-game compatibility.
