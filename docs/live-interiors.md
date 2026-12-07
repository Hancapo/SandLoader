# Experimental live interior switching

Addresses are `GTA5_Enhanced.exe` 1.0.1158.16 RVAs or absolute addresses (image base `0x140000000`).

"Off" is an illusion: the interior looks and plays as if it were not installed, but it is not unloaded from the game's catalogs. Three cases switch live; everything else stays "Restart required: ..." (restart-only save, `SL109`).

1. **New interiors.** A package that is exactly one unpacked new DLC pack (`update/x64/dlcpacks/<pack>/dlc.rpf/` as folders, the pack not shipped by the game) holding only self-contained map content. Such a package is **mounted at every start, enabled or not** (a disabled package of any other kind is not loaded at all). All its YMAPs are served with `CMapData.flags` bit 0 ("off by default", script-managed IPL) in both Enabled states, so the served bytes and the generated archive never depend on `Enabled` (the game's map data cache 0xCE1430 keys on the archive's name and file time; cache restore 0x9369A0 copies bit 0 into def flag `0x100` and the box-streamer ignore bit). Enabled ones are requested at level init; disabled ones stay hidden: no entities, no interior, no collision (its static-bounds group stays disabled), invisible to `GET_INTERIOR_AT_COORDS` (0x1D55890 skips ignored maps).
2. **Edited stock interiors** through the archive switch of [live map switching](live-maps.md) (`NativeMapTransaction`): a replaced stock YMAP placing an interior (contentFlags `0x8`) with the same single `CMloInstanceDef`, and a replaced streamed YTYP keeping its archetypes.
3. **Default entity sets** of such an interior map (only `defaultEntitySets` changed): applied on the interior proxy through the game's `Activate`/`DeactivateEntitySet` 0xC6EF10/0xC70BE0 while the interior is unloaded. `REFRESH_INTERIOR` (`CleanupInteriorImmediately` 0xC65930) is not needed and not called: the switch already requires proxy state 0, and the next population reads the edited list. Sets a script activated that are not in the old defaults are left alone.

Packages that place no interior keep the ordinary rules. Packages that place one but do not qualify are not loaded when disabled and show "Restart required: unpacked DLC pack `<pack>` (interior does not switch live: `<reason>`)".

## Classification of new interiors

At startup, files only: `include/sandloader/live_interiors.hpp`, `src/core/live_interiors`. It runs in `discover()` before `Enabled` is applied; the result is in `Discovery::live_interiors` and `ModPackage::live_interior`. A package with an MLO-placing YMAP inside an unpacked new DLC pack qualifies only when all of these hold (the first failing rule is the row's reason):

- `[Loader] LooseDlc=1`; no active mod replaces `update/update.rpf/common/data/gameconfig.xml` (SandLoader must reserve the proxies); every package file is inside that one pack; no other mod or loose file adds to it.
- The pack root holds only `content.xml` and `setup2.xml`; every other file is in a map archive (`<name>.rpf` folder, no nested archives) and is a `.ymap`/`.ytyp`/`.ybn`/`.ydr`/`.ydd`/`.ytd`/`.yft` or `_manifest.ymf`.
- `setup2.xml`: a `deviceName`, `datFile` `content.xml`, no `startupScript`.
- `content.xml` (small XML reader): `dataFiles` are `RPF_FILE` entries on the pack's device naming its own map archives (each map archive registered), never overlay; change sets only enable those files (any `filesToDisable`/`filesToInvalidate`/`txdToLoad`/`mapChangeSetData`/... content, `DLC_ITYP_REQUEST` or other data file types refuse: permanent YTYPs stay registered regardless of the map state).
- At least one YTYP. `_manifest.ymf` (`CPackFileMetaData`, `map_data::read_manifest`) references only the package's own maps, YTYPs, collisions and MLO archetypes and binds no HD textures. Every MLO-placing map has a manifest type dependency (without one `InitMloProxies` 0xC5A2B0 creates no proxy and the game crashes in `InitEntityFromDefinition` 0xC6EB70 when the interior streams in).
- Every `.ybn` is the interior's own collision (named like an MLO archetype; `CreateStaticBounds` 0xC2E780 copies it into `_Proxy_<n>` slots inside the map's group), a `_manifest` Interiors bound, or in a `mapDataGroup` named like one of the package's maps (anything else would stay solid while hidden).
- Every YMAP: readable; not already script-managed (a script would decide when it appears); no other map flags; content flags within `0x1|0x2|0x8|0x10|0x40` (no `0x180` LOD/distant lights: `REMOVE_IPL` needs a render flush for them, not allowed at render-done; no occluders/instances); no container LODs/occluders/instance data/LOD lights; at most one `CMloInstanceDef` (`FindByMapSlot` 0xC39930 returns the first proxy of a map), its MLO archetype defined as `CMloArchetypeDef` by a package YTYP; parent 0 or another package map (`RemoveGroup` 0x931770 also hides the parent and grandparent); parent chains at most 3 deep, ordered parents first.
- No file leaf name shared with any other mod (any state) or loose file, and no archetype name shared with another interior package.

Name clashes with **stock** files cannot be seen before the game mounts the pack; they are checked when a switch is built (ownership below) and keep the row restart-only. (A pack that intentionally replaces a stock file is not a new interior.)

## Startup

`src/runtime/windows_loader`, `src/game/native_interiors` (`native_interiors::arm`). Before any patch is built the worker checks the interior guard table, installs a MinHook post-hook on `InteriorProxy_CreateStaticBounds` 0xC2E780 (`remember_hook` keeps the guard valid) and records each qualifying package's `Enabled` state.

Only then does `build_patches` (`BuildCacheOptions::live_interiors`):

- serve the YMAPs script-managed (`map_data::script_managed`: inflate, set the flags field, zlib level 9; deterministic);
- mount disabled live-interior packs;
- raise `gameconfig.xml`'s InteriorProxy `PoolSize` by the packages' MLO count. The proxy pool, created by 0xC4D0A0 from the config value for `joaat("interiorproxy")`, has no null check after allocation (0xC5A3C0): a full pool crashes. `SL417` logs the raise.

Unsupported build, Legacy, guard mismatch or hook failure: `WARN SL493`, and live-interior packs follow the ordinary rules (disabled ones are skipped by the build, enabled ones are served unchanged), rows restart-only. The live builder sets the same option, so a toggle builds identical bytes.

## Level init

The hook runs the original, then, when the return address is level init (`0x140C3D76E` inside 0xC3CAA0, after `Fixup` 0xC3C800 and `SortPool` 0xC3DA80: defs, proxies and disabled bounds groups exist, the world has not streamed) or a map change set (`0x140C27D8A` inside 0xC27740), requests every map of each **enabled** package, parents first: `RequestGroup` 0x931640(store, slot, def+12 name hash, false), then 0xC56950(slot, 0), i.e. the `REQUEST_IPL` core. A package any of whose maps is unregistered, not an initialised script-managed def, or (for MLO maps) without its proxy stays hidden as a whole (`ERROR SL496`). `SL412` per map.

## Live switch

`NativeInteriorTransaction`, one per package; render-done safe point under the `native_work` lease. `src/game/native_package_runtime` builds the next generation as for every package (its bytes are identical), then runs only this transaction.

- **build:** the hook armed and the package qualifying (else restart-only); proxy pool not full (`SL417` capacity/used/free); ownership (`NativeInteriors::ownership`): every streamable member is registered and is not in the streaming manager's override map (manager `0x1442F9E48` `+344`/`+352`: directory registration 0xCE3320 records every name an overlay archive took over from an earlier archive, i.e. a stock or other-DLC clash; without the overlay flag the duplicate is refused instead); all members of one map archive resolve to one native archive and different map archives to different ones; and no registered archetype of a package name comes from another type file (registry `0x14444AFF0`). Every map slot exists with def flags `0x100|0x800` and a parent inside the package; MLO maps have their proxy with the expected archetype. Failures: `WARN SL494`, row restart-only.
- **ON:** pending until nothing blocks (below); then `RequestGroup` + 0xC56950(slot, 0) per map, parents first; verify the ignore bits cleared; the level-init state follows (`SL414`). The box streamer then loads the maps; the `CInteriorInst` re-binds the existing proxy by map slot.
- **OFF:** pending until nothing blocks; then 0xC56950(slot, 15) + `RemoveGroup` per map, children first (it sets the ignore bit, clears the required flag, removes a loaded map, disables the bounds group); then waits until every map is unloaded (a load completing afterwards is removed again; 10 s).
- **blocks** (`interior_blocker`; pending, nothing touched, status "Waiting: `<why>`. Gives up in N s without changes."): game busy (change set, island switch, deferred IPL update, content transition), a map streaming (status 2/3), and for OFF the proxy loaded (`+40` state `!= 0`), requested (`+30..+37` requester bytes not all 1), pinned (`+28 & 0x400`) or the map pinned (box flag `0x20`). There is no player-position rule, by design: standing inside or next to the interior does not block; but an interior the player is in stays loaded, so OFF still waits for "the interior is loaded" in that case (the game cannot drop an interior in use). After 60 s: "live interior switch timed out: `<why>`; nothing was changed. Select the mod again" (Last operation; no change, no teleport).
- **commit:** `Enabled` is saved only after the switch applied. A failed save rolls back: ON becomes hidden again (children first, waits for loads in flight up to 10 s, `WARN SL495` if one stays loaded), OFF becomes shown again (always safe). `SL415` when restored.
- **watch:** at idle, every 5 s, a map whose ignore bit disagrees with its package's state (a script calling `REQUEST_IPL` on the name, replay restore `ApplyIplSet` 0x936610, a map change set) is reported once (`WARN SL418`), never corrected (the player could be inside).

## Edited stock interiors

`src/game/native_map_transaction`. `NativeMapCapability` accepts:

- a replaced YMAP whose definition places an interior, when the interior guards match (else "live interior switching is unavailable (SL493: ...)") and the mod file keeps the instance the live proxy froze (archetype `+212`, position `+96`, normalised rotation `+80`, exit portals `+28 & 0x1ff`, group `+43`, the map's entity extents `+112`/`+128`; `0x200` and content `0x8` accepted, everything else as for simple maps);
- a replaced streamed `.ytyp` (MapTypes slot `+16 & 0x10` clear; permanent YTYPs are restart-only).

The transaction compares both generations' files: the interior map's instance with `map_data::instance_refusal` (same archetype/position/rotation/exit portals/group, equal entity extents, one instance; moved or changed instances stay restart-only) and YTYPs with `types_refusal` (same archetype names, interior/object kind and exit-portal count).

A changed YTYP adds every map whose proxy places one of its MLO archetypes and every def depending on it (def+36 high 16 bits / def+24, `NativeMapData::dependants`) to the unloaded set; streamed YTYPs of the archive are drained like assets (refs 0, no dependants).

Every unloaded map that places an interior must be unused before anything is touched (`MapSwitch::ready`: `interior_blocker` with "unused", 60 s pending, then "nothing was changed") and again before its removal (`MapSwitch::hold`; removing it destroys the `CInteriorInst` at once, which forces the proxy to state 0 and moves occupants out). After the archives are rebound, default entity sets removed by the new file are deactivated on the proxy and added ones activated (tints kept for rollback, `SL416`); rollback reverses them before the previous archives are rebound.

## Guards

`native_interiors::unsupported`; any mismatch gives `WARN SL493` at startup and makes interior switching restart-only, while visual and map switching are unaffected. RVA, size and SHA-256 of the whole body (full digests in `src/game/native_interiors`):

**Called**

| RVA | Size | SHA-256 | Function |
| --- | --- | --- | --- |
| 0x931640 | 301 | e3f0eb6b...b003 | `RequestGroup` |
| 0x931770 | 823 | 1e87a105...fac8 | `RemoveGroup` |
| 0xC56950 | 343 | e71ce0d1...f764 | `CompositeImapEntities_SetState` |
| 0x931E90 | 1060 | 02985e74...4e8a | `StaticBounds_SetGroupEnabled` |
| 0xC39930 | 455 | 6780e05e...4d58 | `FindByMapSlot` |
| 0x15A9C0 | 34 | f4f66a5f...c8d8 | `Pool_GetIndex` |
| 0xC14AA0 | 60 | 4003e514...d486 | `Entity_GetInteriorLocation` |
| 0xC6EF10 | 251 | c0d6ff66...0c27 | entity sets |
| 0xC70BE0 | 155 | 1e2e9a8c...9e4d | entity sets |
| 0xC70BA0 | 53 | 12529982...f44b | entity sets |
| 0xC2E780 | 2311 | f024b39e...7344 | `CreateStaticBounds` (hooked) |
| 0xC3CAA0 | 3737 | 31794d57...bad4 | level init (calls 0xC3D769 -> 0xC2E780 and 0xC27D85 -> 0xC2E780 checked) |
| 0x9346D0 | 47 | 23e840e6...b4aa | `IsScriptManaged` |

**Relied on:** 0xC6FFA0 (1524), 0xC3F290 (806), 0xC3F200 (139), 0xC65120 (792), 0xC6EB70 (928), 0xC69C70 (2577), 0xC5A2B0 (272), 0xC5A3C0 (913), 0xC6F300 (698), 0xC712C0 (1011), 0xC3DA80 (1046), 0x928D20 (583), 0xC59EA0 (353), 0x224A7F0 (194, `REMOVE_IPL`), 0xC4D0A0 (294, 97d613ae...561d, proxy pool), 0xD4EF80 (128, ccb9e81e...cccf, ped factory), 0x1D56CF0 (314, 879e454d...648d, `DISABLE_INTERIOR` player test).

**Data:** proxy vtable `0x14262B778` `[0] == 0x140C8A970`; `CInteriorInst` vtable `0x14262B4A0` `[6] == 0x140C8A8F0` and `[11] == 0x140C6EB70`; MLO archetype vtable `0x142671680` `[9] == 0x141332310`; ped factory vtable `0x142633250` `[1] == 0x140D4F030`; plus `NativeMapData::unsupported` (the map guard table) and the `NativeStreaming` guards. The proxy pool pointer is re-decrypted on every use (EncFlag/EncA/EncB `0x1442EA618`/`620`/`628`: `~ROL(ROL(ROL(EncB,28)^EncA,32),(ROL(EncB,28)&0x1f)+3)`).

## Limits

- A new interior pack must be installed before the game starts; adding or removing one needs a restart (proxies, collision copies and manifest data are level-init only).
- Disabled interiors still use their map/collision/proxy slots and manifest entries.
- A script that knows a hidden map's name can still `REQUEST_IPL` it (`SL418`).
- Save/load and the replay editor re-run level init (the hook re-applies the state), but their IPL restore has not been traced.
- Stock-name clashes are found only at switch time.
- The camera position is not checked separately (the proxy state covers a nearby camera).
- Verified only by host tests, not in game.
