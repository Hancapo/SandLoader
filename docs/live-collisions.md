# Experimental live collision switching

Implementation: `NativeBounds` in `src/game/native_map_data`, `read_bounds` in `src/core/map_data`, and `src/game/native_map_transaction`. Addresses are `GTA5_Enhanced.exe` 1.0.1158.16 RVAs or absolute addresses (image base `0x140000000`).

## Scope

A replaced **existing** `.ybn` (stock name, same file set, inside a game archive) switches live through the archive switch of [live map switching](live-maps.md), alone or together with map/asset changes of the same archive. This covers ordinary collisions, `hi@` variants (separate ordinary slots) and interior MLO collisions (slot flag `0x4000`, whose `_Proxy_N` / `_hi@Proxy_N` copies are reused).

A `.ybn` is a slot of the StaticBounds store `0x143ED8D80` ("StaticBounds", file type 6, resource version 43):

- 16-byte slots: `+0` `phBound*`, `+8` name hash, `+12` u16 refs, `+14` u16 flags (`0x2000` copy / `0x4000` MLO source);
- `+216` extents, 32 bytes per slot (min then max);
- `+232` u16 box flags (bit 2 ignored, bit 0 selected, bits 6+ class);
- `+512`/`+520` copy to source map.

There is no player-position rule anywhere, by design: only game-state and in-use waits.

## Restart-only cases

Exact reasons after "Restart required: `<file>`: ":

- new / removed / renamed `.ybn`: "adds a collision file to the archive; new collisions switch only after a restart", "removes a collision file from the archive; removed collisions switch only after a restart" (at profile time: "adds a new collision file; new collisions switch only after a restart");
- "the collision resource version is N (the game loads only version 43)" (`LoadResourceFile` 0x9515E0);
- "the collision root is bound type N, not a composite (the game would create no collision from it)" (`CreatePhysicsInsts` 0x93B0E0 makes no physics instance for other roots);
- "the collision grows beyond its streaming box (...; the game keeps the box from startup)": the union of the non-null children's own boxes (`+0x20`/`+0x30`, untransformed: exactly what `SetResource` 0x93A450 grows extents by) must lie inside the slot's extents (`+216`, tolerance 0.01); a never-initialised (inverted) box accepts any;
- "the collision detail class changes from A to B (...)": the box class `CreatePhysicsInsts` derives from the children's type flags (`+0x90`: 0 when one is neither 0 nor 2, else 1 when one is 2, else 2 when one is untyped) must equal the replaced member's; the slot's class bits are frozen (`store+279 = 1`, cache restore 0x939BB0);
- interior collisions: "the interior collision has no interior copies in the game (new interior copies need a restart)", "the interior that uses this collision cannot be identified", and for an ordinary slot named like an MLO archetype with proxies: "the collision belongs to an interior the game made no collision copies for (new interior copies need a restart)"; "live interior switching is unavailable (SL493: ...)";
- "the collision file is not registered in the static bounds store", "the slot is an interior collision copy", "the collision file cannot be read: ..." / "the collision file it replaces cannot be read: ...";
- guards differ: "live collision switching is unavailable (SL438: `<reason>`)".

Interior collisions while the interior is in use are not refused: the switch waits ("Waiting: the interior is loaded (you or the camera are nearby). Gives up after 60 s without changes.") with the existing interior blocker (`native_interiors`: proxy state 0, unrequested, unpinned) for every interior whose MLO archetype is the source's stem or lists it in the archive's `_manifest.ymf` Interiors.

## Classification inputs

Classification reads two inputs: at profile time (`NativeMapCapability`) the mod's own file; at switch time (`NativeMapTransaction`) the built next-generation archive member and the member it replaces. Package members are converted Legacy to Enhanced by the build's existing conversion path and cache (see [Legacy asset conversion](conversion.md)), so the transaction checks the converted bytes. A Legacy file used as it is (no bridge) reads the same, because both editions share the bound layout and differ only in the bound vtable words (FiveFury `Bounds/BoundHeaders.cs`; `map_data::Bounds::edition` records which one).

## Sequence

`MapSwitch`; render-done safe point, `native_work` lease, nonblocking; steps 1-4 of the map switch unchanged:

- **Step 0.** A busy state (now also the pending world flush byte `0x143D7A478`, consumed by 0x4D9AA0 -> 0x4DB250) refuses the start. Interiors that must be unused (maps and collision copies) keep the switch pending; nothing is touched.
- **Steps 1-4.** Suspend maps, unload deepest-first, wait at least 4 frames, retire assets (collision stays while maps unload).
- **Step 5.** Set box flag bit 2 on every collision slot of the rebound archives and on the interior copies of their MLO sources, remembering each previous bit (the same write `SetGroupEnabled` 0x931E90 makes); `SL432`.
- **Step 6.** From the next callback on (at least one game update, so `UpdateRequests` 0x92D280 has dropped required flag 1): a busy state waits; drain the copies, then the archives' collisions (`NativeStreaming::drain`: `RemoveObject` 0xCE4CD0 only with module refs `vt[25]` 0x951580 `== 0` and `flags & 0xfbfffc == 0`; never steals a request, a dependant or an interior's `0x40`), then re-retire the assets. When everything is idle (`SL433`), **in the same callback**: `NativeArchiveChange::commit`, restore exactly the bits SandLoader set that are still set (an owner such as `REQUEST_IPL` of a bounds group keeps its choice; `SL434`), restore map streamability.
- **Step 7.** Wait for every previously loaded collision to load again (status 1) or, after 3 s, for the streamer to stop selecting its stock box (`SL435`), together with the maps.

Steps 1-6 time out after 15 s ("... collision slot N stays in use ..." / "interior collision copy N ..."), step 7 after 20 s; failures are `WARN SL492` and roll back. Rollback mirrors the sequence: suspend maps, unload, retire, bit 2, drain, `NativeArchiveChange::rollback`, restore bits, restore maps (`SL436`); before the rebind only the bits are restored. A failed rebind is retried from step 6, which drains again first.

Never called: StaticBounds `Remove`/`DestroyPhysicsInsts`, `BoundsPhysics_DestroyInst`, `phSim`/`phLevel` functions, `SetGroupEnabled`, `ModifyHierarchyStatus`, `RemoveAll`, `LoadAllRequestedObjects`, render or physics flushes. The game's unload path itself defers the physics level index free to the next simulator update (0x1079980 / 0x107EEF0).

## Unchanged collisions in a rebound archive

Every `.ybn` of a rebound archive (changed or not, `hi@`, MLO sources and their copies) goes through steps 5-6, also when no `.ybn` changed. Merely waiting for them to unload does not work: `ClearRequiredFlag` 0xCEBBA0 only queues a loaded object and the box streamer keeps flag 1 on every slot it selects, so a switch anywhere near (or with resident but unrequired collision) would time out. With mismatching collision guards (`SL438`) `.ybn` files stay wait-only. Other non-map members (YCD, YNV, YND, permanent YTYPs) are only waited for.

## Guards

`NativeBounds::unsupported` checks RVA, size and SHA-256 of the whole body of: 0x93A810 `Remove`, 0x93A8B0 `DestroyPhysicsInsts`, 0x93A450 `SetResource`, 0x93B0E0 `CreatePhysicsInsts`, 0x93AEF0 `Load`, 0x9515E0 `LoadResourceFile`, 0x93B650 `GetDependencies`, 0x951580 `GetNumRefs`, 0x9514E0 `RemoveRef`, 0x15B0D0 `RegisterByName`, 0x92D520 `HasLoadedAround`, 0x104C360 `UpdateStreaming`, 0x1055050 `CreateInst`, 0x10553D0 `DestroyInst`, 0x1079980 `phSim_DeleteObject`, 0x107EEF0 `CommitDeferredAddsDeletes`, 0x939BB0 `CacheRestore`, 0x4D9AA0 `DeferredMapUpdate`. Plus:

- `NativeMapData::unsupported` (box streamer 0x92CE10/0x92D280, `RemoveObject`, `ClearRequiredFlag`);
- the store vtable `0x142612820` (`[7] [8] [9] [11] [14] [21] [22] [23] [25] [27] [43] [44]`);
- the physics interface `store+448 == 0x1428D4B48` (vtable `0x142656F70`, `[1]` 0x1055050, `[2]` 0x10553D0);
- the deferred physics delete byte `0x144469F33 == 1`;
- the pool layout (stride 16).

Any mismatch: `WARN SL438` at startup; changed `.ybn` stay restart-only and unchanged ones wait-only; maps, interiors, DLC map packs and visual switching are unaffected.

## Limits

- Entities on a collision being swapped fall (`HasLoadedAround` 0x92D520 counts ignored slots as loaded).
- The slot keeps its stock streaming box and class, so an edit must stay inside them.
- The collision-triangle cache (0x2B9E60, identity not confirmed) revalidates by slot contents at its next scan: residual risk, to be soak-tested.
- Verified by host tests only, not yet in game.
