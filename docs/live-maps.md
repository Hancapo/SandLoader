# Experimental live map switching

Addresses below are `GTA5_Enhanced.exe` 1.0.1158.16 RVAs (or absolute addresses with the default image base `0x140000000`).

## Scope

A package switches live when every file is a captured visual file (see [Live package toggles](live-packages.md)) or a replacement of an existing simple YMAP or of an existing YTD/YDR/YDD, all inside game archives. The same archive switch also covers:

- existing interiors with the same instance and streamed YTYPs keeping their archetypes: see [Live interior switching](live-interiors.md);
- existing YBNs: see [Live collision switching](live-collisions.md).

These stay "Restart required: `<file>`: `<why>`" (restart-only save, `SL109`): new files, new/removed/unsupported YBNs, `_manifest.ymf` changes, moved/changed interiors, permanent YTYPs, LOD-light/occluder/instance maps, script-managed (def flag `0x100`) or IPL/island-owned maps, and DLC packs.

## Capability

Checked at profile time (`NativeMapCapability`, `src/game/native_map_transaction`):

- The file's leaf must already be registered (`FindSlot`), with a direct streaming handle whose archive record's packfile resolves to the file's archive (`NativeMounts::archive_path`; a parent-relative name matching the path's tail is accepted, and the transaction then checks every TOC entry against the registration), in a rebindable registration mode (`NativeArchiveChange::unsupported`).
- A YMAP must also have an initialised definition (`0x800`) without flags `0x100`/`0x200`/`0x4000`, not be in the IPL swap table (`store+512`, 21x28 bytes), and have content flags within `0x1|0x2|0x10|0x40`.
- The mod's file (`include/sandloader/map_data.hpp`; self-describing RSC7 v2 META, root `CMapData` `0xD3593FA6`) must have no MLO instances, container LODs, occluders, instance data or (distant) LOD lights; the same parent hash, flags and content flags as the definition; and streaming/entity extents inside the definition's (`store+464`/`store+232`).

The game keeps these values from the first initialisation (`InitFromData` 0x928F70, cache restore 0x9369A0) and never re-initialises an `0x800` def, so a replacement that changes them needs a restart. Unreadable maps are restart-only.

## Transaction

`NativeMapTransaction`: one per package. Maps run before visual consumers in the same `PackageOperation`, so `Enabled` is persisted only after both apply.

1. Build the next generation (existing worker). Export the current and next standalone copy of each affected archive and stage immutable NG snapshots (`live_files::archive_snapshot`, no route). Compare every member: added/removed files, nested RPFs, a changed `_manifest.ymf` or changed non-map/asset members make the package restart-only (`SL491`). Changed YMAPs are rechecked against their definitions with the actual next bytes (both directions).
2. Refuse if a change set / island switch / deferred IPL update / content transition / world flush is pending (runtime child map `0x143ED9590`, `0x143D73F44`, `0x143E82CB1/2`, content manager `+380 == 2` or a pending change-set loading screen, `+384 & 7`, world flush byte `0x143D7A478`) or a loaded affected map is script/interior owned.
3. Set the box-streamer ignored bit (`SetStreamable` 0x934AF0) on every YMAP of the archives plus all descendants (any archive); the box streamer (0x92CE10/0x92D280) then drops its own required flag. `SafeRemove` 0x934650 each loaded map deepest-first, only when `flags & 0xfbfffc == 0` and `refs == 1` (requested/loading ones are cancelled through `RemoveObject` only when unowned).
4. Wait at least four frames for draw-list type/drawable refs, then drain the archives' YDR/YDD/YTD/YFT with the existing `NativeStreaming::drain` (refs 0, no flags) and require every other member (permanent YTYP, YCD, ...) and the archive header to be idle; never steal a reference. YBNs are drained after this step (see [Live collision switching](live-collisions.md), steps 5-6).
5. Rebind each archive (`NativeArchiveChange`: close, source exchange to the snapshot, directory re-registration; size changes are re-registered too). A byte-identical `_manifest.ymf` is kept and its re-read suppressed for that one archive through a hook on the post-directory callback 0x50CB70 (its caller 0xCE40E0 ignores the result; the data was appended at startup).
6. Restore the ignored bits exactly (a bit a script cleared meanwhile is kept) and wait for every previously loaded map to load again (status 1), or, after 3 s, for the streamer to stop selecting it.

Steps 3-4 time out after 15 s, step 6 after 20 s. Any failure rolls back: before step 5 only the ignored bits are restored; afterwards the maps are unloaded again, the previous archive sources are rebound and the bits restored, retried across frames until it succeeds; the streamer then reloads the old content.

Never called:

- `Fixup` (0x935A30) and `LoadAllRequestedObjects` (0xCF03F0): they block until IO worker threads finish while the `native_work` lease would hold other threads, and replacements of initialised defs do not need re-initialisation.
- `RenderThread_Flush`: it would re-enter render synchronisation from the render-done callback; the frame wait plus refcount polling replaces it.

## Guards

`NativeMapData::unsupported` checks RVA, size and SHA-256 (listed in `src/game/native_map_data`) of: `SafeRemove` 0x934650, `SetStreamable` 0x934AF0, `Remove` 0x9344C0, `FinishLoading` 0x933B90, `InitFromData` 0x928F70, cache restore 0x9369A0, box streamer 0x92CE10/0x92D280, `ApplyIplSet` 0x936610, deferred map update 0x4D9AA0, `ExecuteChangeSet` 0xC27740, `GetNumRefs` 0x32A30, `FindSlot` 0x2B790, `AddRef`/`RemoveRef` 0x272F0/0x276A0, `ClearRequiredFlag` 0xCEBBA0, `RemoveObject` 0xCE4CD0, and the store vtable `0x142612200` (`[9] [22] [23] [25]`). `arm_manifest_suppression` checks 0x50CB70 and interface `vt[15]`.

Any mismatch disables live maps at startup (`WARN SL490`); map files then stay restart-only and visual switching is unaffected. The manifest hook is installed only when some package has map files.

## Limits

- The area must be unloaded enough that its map types are not resident. In practice: switch far away from the changed area (collisions are drained, see [Live collision switching](live-collisions.md)).
- Assets still used by entities of other archives or by peds/vehicles/scripts keep the switch waiting until it times out.
- The archive export runs on the game thread (a frame hitch proportional to the archive size).
- Verified only by host tests, not in game.
