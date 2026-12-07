# Experimental live DLC map switching

Addresses are `GTA5_Enhanced.exe` 1.0.1158.16 RVAs or absolute addresses (image base `0x140000000`).

DLC map packs made of story-mode map change sets switch on and off while the game runs, using the game's own per-set change-set functions. The reference case is `the_goat`: two `GROUP_MAP_SP` sets that enable an interior placement archive, an interior archive and an overlay archive replacing stock Vespucci files.

A qualifying pack is **mounted at every start, enabled or not**; disabled means its `GROUP_MAP_SP` change sets are not applied (the pack is registered but inactive). Its generated archive is identical in both states. The player sees only the game's busy spinner (bottom right, "Applying `<mod>`..." / "Removing `<mod>`..."), not the change sets' loading screen.

## Classification

At startup, files only: `include/sandloader/live_change_sets.hpp`, `src/core/live_change_sets`. It runs in `discover()` after the interior classifier; the result is in `Discovery::live_change_sets` and `ModPackage::live_change_set`.

A package whose unpacked new DLC pack's `content.xml` defines a change set with `mapChangeSetData` is a candidate. It qualifies only when all of these hold (the first failing rule is the row's reason, "Restart required: unpacked DLC pack `<pack>` (its map change sets do not switch live: `<reason>`)"; such packs keep the ordinary rules):

- `[Loader] LooseDlc=1`; every package file is inside that one pack (a `dlc.rpf`); no other mod or loose file adds to it; the pack root holds only `content.xml` and `setup2.xml`; everything else is in map archives (`<name>.rpf` folders, no nested archives) and is `.ymap`/`.ytyp`/`.ybn`/`.ydr`/`.ydd`/`.ytd`/`.yft` or `_manifest.ymf`.
- `setup2.xml`: `deviceName`, `datFile` `content.xml`, `nameHash`, no `startupScript`, not a level pack, no sub-packs, no change sets outside groups; groups only `GROUP_STARTUP` (its sets must change nothing) and `GROUP_MAP_SP` (at least one set; `GROUP_MAP` = multiplayer and any other group refuse).
- `content.xml`: every `dataFile` is an `RPF_FILE` of the pack's own device and archives, registered disabled (only a change set mounts it; overlay allowed); no other sections with content; every `GROUP_MAP_SP` set is defined, enables at least one registered archive through `mapChangeSetData`/`filesToEnable` and uses nothing else (`filesToDisable`/`filesToInvalidate`/`txdToLoad`/`residentResources`/`executionConditions`/... refuse; `requiresLoadingScreen`, `loadingScreenContext` and `useCacheLoader` are accepted); every archive is enabled by a `GROUP_MAP_SP` set; no change set with map data outside `GROUP_MAP_SP`.
- `_manifest.ymf` (META or PSO; the PSO reader in `src/core/map_data` also lets live-interior packs ship PSO manifests): only in non-overlay archives (an overlay manifest would change stock maps); the maps, YTYPs, map groups and interiors that receive dependencies are the pack's own (dependencies are appended at mount and never removed; what they depend on may be stock); grouped collisions are own; no HD texture bindings.
- Every YMAP is readable with extents (they define the area the player must keep away from) and has at most one MLO instance.
- No file leaf name shared with any other mod (any state) or loose file (for overlay members this is "another pack overlays the same stock file": the game's override map keeps only one previous owner, so reverting out of order would hand the name back to a closed archive), and no other candidate with the same `setup2` `nameHash`.

Stock-name stacking by packs SandLoader does not ship is checked when a switch is built (overlay ownership below).

## Startup

`src/runtime/windows_loader`, `src/game/native_change_sets` (`native_change_sets::arm`, right after the interior arm). The worker checks the guard table below, installs four MinHook hooks (`remember_hook` keeps every guard valid) and records each qualifying package's `Enabled` state. `build_patches` (`BuildCacheOptions::live_change_sets`) then mounts disabled qualifying packs (registered in `dlclist.xml`, served unchanged) and raises `gameconfig.xml`'s InteriorProxy `PoolSize` by the packs' MLO count (a never-applied pack creates its proxy on the first switch on; `SL421`).

Unsupported build, Legacy, guard mismatch or hook failure: `WARN SL497`, change-set packs follow the ordinary rules (disabled ones are not mounted), rows show `On/Off (restart)`.

Hooks:

- `ExecuteChangeSetTracked` 0xC272A0 pre-hook: when the pack (arg 2, `+128` name hash) is a disabled qualifying pack, the group is `GROUP_MAP_SP` (`0x578F99E2`) and the call is not SandLoader's own, return without calling the original (this also skips the loading-screen request it would make). Covers session init (`ExtraContent` Init 0xC25D9B: every save load / MP to SP return), `MountPacks`, `ON_ENTER_SP` (trainers) and the TU path. `SL422`.
- `ExecuteChangeSet` 0xC27740 pre-hook, same rule: Rockstar Editor replay playback (`SyncMapChangeSetsToList` 0xC2B600) calls it directly. `SL422`.
- `BeginChangeSetLoadingScreen` 0xC276B0 pre-hook: skipped only inside SandLoader's own call (`thread_local` `OwnCall` scope); the game's own loading screens are untouched.
- `Game_DeferredMapUpdate` 0x4D9AA0 pre-hook (per-frame map update, main thread; the game runs the island switch here): runs one step of the running switch, then the original.

## Live switch

`NativeChangeSetTransaction`. The runtime builds the next generation as for every package (the pack's generated archive must be the same file, else restart-only), then starts the switch from the render-done tick under the `native_work` lease. All game work runs in the 0x4D9AA0 pre-hook **without** the lease, because the change sets wait for IO/worker threads that the lease would block.

- **build:** the game holds the pack (extra-content manager `*(image+0x29CAFC8)`: 288-byte records at `+40`, count `+48`, name hash `+128`), its `GROUP_MAP_SP` set list (`+152`/`+160`) equals `setup2.xml`'s, and the pack is all-on or all-off (applied `{group,set}` list `+264`/`+272`). For ON the proxy pool has room for the pack's new interiors; for OFF every member of an overlay archive is served by one native archive (else another archive stacked on it). Failures: `WARN SL498`, row restart-only.
- **pending:** nothing touched while something blocks; row "Waiting: `<why>`. Gives up in N s without changes."; after 60 s "live DLC map switch timed out: `<why>`; nothing was changed" (Last operation). Blockers: the busy states of map switching (map change set / island switch / deferred IPL update / content transition: `mgr+380 == 2` or `(mgr+384) & 7`), a loading screen (0x530640), a player warp (`0x1442E8740`), the Rockstar Editor (`0x143E31ACC != 0`, heuristic; clip loading `0x143E03A67`), the screen not faded in (`ScreenFade` 0x160D10: a cutscene, mission or script transition), SandLoader's manifest suppression scope. The player's position is deliberately **not** checked: the switch runs even inside the pack's interior or in the changed area; the game relocates a player standing in a reverted interior (0xC2F300) and the player may fall through the ground until the area streams back.
- **spinner:** `BusySpinner_On` 0x1818E80(text, icon 5, source 3). Source 3 is the one slot no game code uses (1 = scripts, 7 = loading screens, 5 = editor ...); the update 0x18186E0 shows the first non-empty slot from 1 up, so a script's own spinner (slot 1) wins. Text is at most 63 bytes UTF-8 (cut with "..."). The switch waits 300 ms (at most 2 s) until the spinner is on screen (0x1818F50 and state `0x1447C7048 == 4`), checks the blockers again (if one appears: spinner off, pending again), then:
- **sets:** **one change set per frame** in `setup2.xml` order, inside `OwnCall`. ON = `ExecuteChangeSetTracked(mgr, pack, &GROUP_MAP_SP, &set, 7)` (flags 7 as the game's single-set callers use: override records, loading-screen request = suppressed, MapTypes/manifest finalisation); OFF = `RevertChangeSetTracked(mgr, pack, &group, &set, -1, 3)` (what `RevertGroupForPack` does per set). Each call is synchronous and blocks the main thread (teardown, worker/streaming idle waits, two render flushes, mount/unmount, blocking `Fixup` for new defs): an estimated 0.3-2 s per set for `the_goat`, measured in `SL424`. The screen shows the frozen last frame with the spinner meanwhile (the render thread waits for the main thread; without the loading screen nothing else is drawn). Each set is verified in the applied list right after its call.
- **commit:** after the last set the pack is verified (applied list; overlay ownership when on; map ignore bits and the proxy's `+28 & 0x2000` disabled flag are observed and logged as `SL498` if unexpected), the hook state follows (`SL425`), `Replay_ResetRecordState(0)` 0x783A80 runs (as `ON_ENTER_SP`/`MP` do), then the spinner stays until streaming settles (pending request counter `0x1442FA00C <= 0` and no busy state; at least 1 s, at most 30 s, `WARN SL498` then) and is turned off. Only then is `[Mod:<folder>] Enabled` saved.
- **restore:** a set that does not apply/revert, a failed verification or a failed save reverts every changed set again, last first, one per frame, with "Restoring `<mod>`..." on the spinner; the hook state is set back (`SL426`; `ERROR SL499` when a set cannot be restored: restart the game).
- **watch:** at idle, every 5 s, a pack whose applied sets disagree with its `Enabled` state (replay of a clip, a trainer's `ON_ENTER_MP/SP`, a failed restore) is reported once (`WARN SL429`), never corrected.

## Why there is no loading screen, and why skipping it is safe

The change sets request `loadingScreenContext` `LOADINGSCREEN_CONTEXT_LAST_FRAME` = 10 (enum hash table `0x1428B21E0`). `LoadingScreens_Init` 0x52EEE0(10) loads the `gtav_logo` texture dictionary and the `LOADINGSCREEN_STARTUP` movie (mode 3, `SET_CONTEXT` 3, "Loading Story Mode" button text) and **replaces the render thread's render function** with the loading-screen renderer 0x52FE30 (0x530DE0: device clear-like call, movie, logo, spinner): a full loading screen, not a frozen frame.

Besides drawing, `BeginChangeSetLoadingScreen` 0xC276B0 does only this: `Shutdown` (a no-op when none is active), the streaming keep-alive callback 0xCE5E50 (`ModifyArchiveHierarchy` calls it itself), one `RenderThread_Flush` (the change set flushes twice itself) and `mgr+384` bits 0/1. Those bits are read only by the manager update's loading-screen-end branch (`0x1456ED703..`: bit 1 -> wait one update -> pending requests `<= 0` -> `Shutdown`; bit 0 alone is cleared) and `IsChangeSetLoadingScreenActive` 0xC282D0; `ExecuteChangeSet`/`RevertChangeSet` never read `+384` (checked over 0xC20000-0xC40000). Skipping it for SandLoader's calls therefore leaves `+384` at 0 and changes nothing but the picture. That the world renderer keeps working while the main thread is blocked is what every change set without `requiresLoadingScreen` already relies on (the change set flushes the render thread itself before tearing anything down).

Busy spinner: On 0x1818E80 / Off 0x18186A0 / IsShown 0x1818F50 / Update 0x18186E0 / Render 0x1818BC0, `BUSY_SPINNER` Scaleform, 10 slots of `{i32 icon, char text[64]}` at `0x1447C6CD0`. The script native `END_TEXT_COMMAND_BUSYSPINNER_ON` is the thunk `0x14529765C` -> `0x1413E8890` (text command type 14, source 1).

## Guards

`native_change_sets::unsupported`; any mismatch gives `WARN SL497` at startup and makes DLC map switching restart-only, while visual/map/interior switching are unaffected. RVA, size and SHA-256 of the whole body (full digests in `src/game/native_change_sets`):

- **hooked:** 0x4D9AA0 1285 f36f71ae...44f4, 0xC272A0 516 1d5c0fb1...0c9d (also called), 0xC27740 1849 05cf23e4...0cb3, 0xC276B0 129 be7517fc...853d;
- **called:** 0xC274B0 509 249b8c4e...6b37, 0x783A80 182 959ea2ac...6fa6, 0x1818E80 208 bba9d973...a78f, 0x18186A0 45 eba89811...da94, 0x1818F50 8 20ffbeaa...e688, 0x160D10 24 99d8d7ad...2e34, 0x530640 11 c2c58084...89d4;
- **relied on:** the change-set function table (0xC26FF0, 0xC27E80, 0xC2F090, 0xC2D560, 0xC25610, 0xC39440, 0xC39B00, 0xC3AA70, 0xC2F4D0, 0xC2E0B0, 0xC39110, 0xC391B0, 0xCE3BB0, 0xCE3320, 0xCEDB50, 0x9356A0, 0x935790, 0x935240, 0x935490, 0xC2DF90, 0xC2E050, 0xC2E780, 0x935A30, 0x926EE0, 0xC2F300, 0x127A3A0, 0xCEECD0) plus 0x18186E0 768, 0xCE5E50 35, 0x52EEE0 2212, 0x530380 616, 0xC282D0 17, 0x7C75E0 636 (replay state), 0x676210 425 (editor flag); the manager update stubs 0xC26640/0xC26610 start with `E9`; `native_interiors::unsupported` (player, proxies, map data).

Data checked when a switch is built: `mgr != 0` and `mgr+385 == 1` (core init done), the pack record and its group list.

## Limits

- Verified by host tests only, not yet in game.
- The freeze per set is real (the main thread cannot draw).
- The editor-state test `0x143E31ACC != 0` is a heuristic (logged with its value when it blocks).
- Cutscenes and missions are only caught through the screen fade (a faded-in cutscene does not block).
- Scripts holding handles to map objects of the pack are not detected.
- The pack must be installed before the game starts.
- Once it was on, a disabled pack still uses its archive registrations, map/collision slots, proxy and manifest entries.
