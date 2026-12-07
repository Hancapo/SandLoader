# Architecture: source map and implemented behaviour

Files are referred to by folder and filename stem; a stem may be split across several `.cpp` files.

## Targets

| Target | Sources | Role |
| --- | --- | --- |
| `sandloader_core` (static library) | `include/sandloader/`, `src/core/` | discovery, RPF/crypto, caches, settings, map data; shared by the ASI, the checker and the tests |
| `sandloader_game` (static library) | `src/game/` | native game-side integration: live files, streaming, settings, map/interior/change-set switching |
| `sandloader_runtime` (static library) | `src/runtime/` | Windows hooks and start-up, loading UI, Mods tab: everything of the ASI except `DllMain` |
| `SandLoader` (`SandLoader.asi`) | `src/runtime/entrypoint.cpp` | the ASI: `DllMain` plus the libraries above |
| `SandLoaderCheck` | `src/tools/check_tool` | command-line checker (see [packaging](packaging.md#sandloadercheck)) |
| `SandLoaderConvert.dll` (optional) | `converter/` | .NET NativeAOT conversion bridge (see [Legacy asset conversion](conversion.md)) |

## Modules split across files

Each larger module keeps its main file under the original name plus an `*_internal.hpp` header (namespace
`<module>_detail`) shared only by its own files:

| Module | Files |
| --- | --- |
| `rpf` | `rpf.cpp` (archive reading, TOC encode/decode), `rpf_prepare.cpp` (mod file → entry bytes, build cache), `rpf_patch.cpp` (override-mode patching), `rpf_package.cpp` (package-mode composition), `rpf_build.cpp` (`build_patches`) |
| `loose_dlc` | `loose_dlc.cpp` (discovery, checks, build/prune), `loose_dlc_writer.cpp` (RPF7 writer), `loose_dlc_rebuild.cpp` (NG rebuild of packed archives for Enhanced) |
| `native_settings` | `native_settings.cpp` (image checks, parser, `stage_*`), `_objects`, `_timecycle`, `_weather`, `_clouds` |
| `native_map_transaction` | `native_map_transaction.cpp` (planning, wiring, public API), `native_map_switch.cpp` (switch state machine), `native_map_capability.cpp` (file classification, refusal rules) |
| `windows_loader` | `windows_loader.cpp` (start-up, logging), `windows_loader_hooks.cpp` (Win32/NT file hooks), `windows_loader_worker.cpp` (IAT patching, patch build/publish) |
| `check_tool` | `check_tool.cpp` (CLI, output), `check_tool_checks.cpp` (individual checks), `check_tool_report.cpp` (report assembly) |

## Core library (`include/sandloader/`, `src/core/`)

### Discovery and packages

- **`loader`** (`include/sandloader/loader.hpp`, `src/core/loader`): discovery, redirects, patch spans and the builder interface.
  - Path normalization and first-component aliases, override indexing, exact-key redirect replacement, MSVC hash-list first suffix match, watched outer archives, DLC candidate collection, XML suppression/generation, intersecting read spans, last-span overlap precedence, virtual-tail zero fill and full-read gates.
  - Hook normalization folds case/backslashes but preserves every separator; discovery normalization separately collapses and trims separators.
  - Stored RPF entry names use case folding alone for lookup and insertion order; slash-like characters inside those names are not cleaned up into other names.
  - Automatic DLC XML admits each pack URI once, including repeated candidates from `dlc.rpf`/`dlc1.rpf`/`dlc2.rpf`. Membership folds ASCII case and slash direction across stock XML and newly queued rows. Existing stock XML is preserved, not cleaned up or deduplicated wholesale. Each added/skipped candidate is logged.
- **`mod_packages`**: `mod.json` metadata, reserved resources, package settings, loose/package discovery and priority resolution before archive construction (live-interior packages are resolved in both `Enabled` states). See [Named mod packages](mod-packages.md).
- **`package_state`**, **`visual_settings`**, **`settings`**: package state for live toggles, `visualsettings.dat` parsing, and INI settings.
- **`layout`** (`include/sandloader/layout.hpp`): the on-disk paths (see [On-disk layout](layout.md)).
- **`live_cleanup`**: removal of stale live sessions.
- **`file_identity`**, **`build_cache`**: the file-identity digest store and the persistent build cache (see [packaging](packaging.md#persistent-build-cache)).
- **`native_ui`** (`src/core/native_ui.hpp`): host-testable parts of the native menu.
- **`mini_xml.hpp`**: the small XML reader used for `content.xml`/`setup2.xml`.

### Archives

- **`rpf`** (`include/sandloader/rpf.hpp`, `src/core/rpf`): OPEN/AES/NG RPF7 parsing/encoding, raw deflate, directory traversal, existing binary replacements, metadata conflicts against the stock entries, root relocation, duplicate additions, TOC-space fallback, raw binary additions (including empty files and 32-bit payload lengths), fitting nested patches, immediate-child contiguous rebuilds, deeper-growth rejection, sticky grown-index rollback, and stock descendant offsets after ancestor relocation.
  - AES/NG TOCs are re-encoded, including the new archive length for relocated/grown Legacy NG archives. Binary NG payloads use their filename and uncompressed size. Archive inputs are read-only.
  - Outer archive groups follow MSVC hash-list order, preserving cache conflict precedence when distinct archives have identical stock TOC signatures.
  - Deferred nested payloads and entry edits use the stock 32-bit hash keys; shared storage follows hash-list write order. Rejected out-of-file deferred payloads also discard their staged TOC edits.
  - Archives sharing a physical base retain the first rebuild snapshot, while each override uses its current traversal's decoded TOC for entry lookup.
  - Nested rebuilds select deferred replacements before reading stock size prefixes or payloads, and normalize untouched empty entries to offset zero.
  - Ordinary TOC edits publish individual 16-byte spans in both modes. Legacy additions publish an expanded TOC; top-level NG growth rekeys entries and names in one span starting after the unchanged 16-byte header.
  - Ordinary edits serialize/encrypt only their changed entries, so an untouched entry outside the encoder's supported field range does not block sibling edits. An individual entry's encoding/encryption failure logs a diagnostic and skips that metadata span, preserving other edits and already-staged payloads.
  - Full addition/rebuild TOCs use unchecked AES calls: both entry/name calls are attempted, including after one fails, and partial output survives. An AES failure can therefore publish an unusable TOC on those paths.
  - Append cursors and grown Legacy sizes stay sector-aligned. Non-growing archives publish no virtual-size override, and fitting NG edits keep the stock key length even if the physical source length is not sector-aligned.
  - Explicit nested lengths, including zero, are retained for NG key selection. The `read_toc` length argument defaults to physical size only when omitted.
  - Each queued addition re-resolves and validates its parent after earlier TOC insertions; a missing/non-directory parent is rejected before appending data.
  - Legacy TOC room ends at the earliest nonzero file offset, including empty files. Without such an offset, additions fall back to existing entry edits; physical EOF is not used as a substitute header boundary.
  - Encoded file sector offsets stay below the reserved `0x7FFFFF` directory marker.
- **`loose_dlc`** (`include/sandloader/loose_dlc.hpp`, `src/core/loose_dlc`): unpacked new DLC pack collection, layout/sanity checks, deterministic NG RPF7 packing, reuse and pruning (see [Loose DLC packs](loose-dlc.md)), and the inspection and NG rebuild of packed whole archives with OPEN/plain or mis-keyed tables (see [Packed archives rebuilt for Enhanced](enhanced-rebuild.md); `build_patches` calls it, `windows_loader` serves or withholds the result).
- **`compression`**: Zopfli raw deflate with 15 iterations, followed by miniz level 10/raw-window fallback only for null/empty Zopfli output. zlib is the decoder. No compression option changes this policy.
- **`cache`** (`include/sandloader/cache.hpp`, `src/core/cache`): Enhanced 64-byte TOC matching, four-byte-grid cache slot sizing, integrity restamping, module-directory write probing, verified temporary-file length and atomic commit.
  - Generated `dlclist.xml`/`gameconfig.xml` use the same directory probe, then are written and queued as ordinary file overrides. Each generator is independent; an output-open failure skips only that file without selecting another directory. Opened XML files are queued without post-write verification.
  - Enhanced nested data may append at the outer EOF; its relative TOC offset goes into the cache without invoking the Legacy contiguous-rebuild path.
  - Missing cache entries and insufficient TOC room produce diagnostics.
  - Cache publication applies all expanded TOCs before individual entry edits, preserving that precedence even when different archives match the same slot.
  - Entry-only edits require only their own cache range to fit; an incomplete cached TOC does not discard valid entry edits or the physical archive spans. Additions to an incomplete cache use the same insufficient-room fallback, retaining existing edits and already-appended addition payloads.
  - A failed 64-byte archive signature read is a cache miss; physical entry and payload patches survive, including for small nested archives at physical EOF.
  - Failed cache publication retains archive spans but publishes no cache path, including when a previous run left a cache file in the output directory.
  - Cache integrity inputs of 64 bytes or less are rejected.
  - `patch_directory_keys`/`in_patch_directory` identify the loader's own patch directories (see Windows loader below).

### Crypto

- **`crypto`** (`include/sandloader/crypto.hpp`, `src/core/crypto`): AES-256 ECB through Windows CNG and the NG 17-round transforms, with validated inverse-table derivation.
  - Partial final blocks are preserved. AES buffers shorter than 16 bytes bypass key/provider setup. The AES helper ignores the chaining-property return status.
  - Provider/key setup requires status zero; the transform accepts nonnegative statuses only when the reported output length matches the complete blocks.
  - The TOC reader attempts both AES decrypt calls despite reported failures, then parses their output with the existing structural checks.
  - FiveFury.NET is an independent test consumer.
- **`crypto_discovery`** (`src/core/crypto_discovery`, `.hpp`): automatic executable key scanning, decoding of the embedded NG material when it was built in, and the filename-byte mapping. See [Crypto material](crypto.md).

### Conversion and map data

- **`convert`** (`include/sandloader/convert.hpp`, `include/sandloader/sl_convert.h`, `src/core/convert`) and `converter/`: Legacy to Enhanced resource conversion, the bridge loader and its C ABI, and the NativeAOT bridge project (see [Legacy asset conversion](conversion.md)).
- **`map_data`** (`include/sandloader/map_data.hpp`, `src/core/map_data`): META reader for YMAP headers and MLO instances, YTYP archetypes, `_manifest.ymf` (META and PSO), YBN bounds; the `script_managed()` served-map writer; live map/interior refusal rules.
- **`live_interiors`** (`include/sandloader/live_interiors.hpp`, `src/core/live_interiors`): new-interior package classification (`content.xml`/`setup2.xml`/`_manifest.ymf`/YMAP/YTYP rules, clashes). See [Live interior switching](live-interiors.md).
- **`live_change_sets`** (`include/sandloader/live_change_sets.hpp`, `src/core/live_change_sets`): DLC map change-set pack classification. See [Live DLC map switching](live-dlc-maps.md).

## Native game integration (`src/game/`)

Compiled into the ASI; each module checks its own guard table of `GTA5_Enhanced.exe` function bytes before touching game state.

- **`native_mounts`**, **`native_archive`**: resolving the game's mounted archives and rebinding an archive to a new source (`NativeArchiveChange`).
- **`native_streaming`**, **`native_work`**: streaming drains and the `native_work` lease for render-done work.
- **`native_settings`**, **`native_settings_batch`**, **`native_modifiers`**, **`native_clouds`**, **`native_cloud_archive`**, **`native_visual_transaction`**: live visual consumers (see [Live package toggles](live-packages.md)).
- **`native_package_files`**, **`native_package_runtime`**: package capability checks and the live package runtime (generations, transactions, restart-only saves).
- **`native_map_data`**, **`native_map_types`**, **`native_archetypes`**, **`native_map_transaction`**: map/collision store access and the live map/collision switch (see [Live map switching](live-maps.md) and [Live collision switching](live-collisions.md)).
- **`native_interiors`**: interior guards, level-init hook, proxy pool/player/override-map readers, `REQUEST_IPL`/`REMOVE_IPL` core, the live on/off switch.
- **`native_change_sets`**: change-set hooks and the live DLC map switch.

## Runtime (`src/runtime/`)

- **`entrypoint`**: ASI process-attach initialization and process-lifetime module pinning. Loading is handled by the user's ASI loader.
- **`version.rc.in`**: SandLoader name and version in Windows file properties.
- **`windows_loader`**: executable-root `SandLoader/mods` discovery (`SL199` for the old mods folder), IAT import interception, Win32 and NT opens, whole-RPF redirects, handle tracking, read overlays, virtual sizes, attributes, EOF/cursor handling, processed-module cache, module selection, bounded startup polling, direct DLL-load notifications, and committed-cache redirection. Details below.
- **`live_files`**, **`live_visual`**: immutable file routes and archive snapshots for live generations; the visual side of live toggles.
- **`loading_ui`**, **`loading_progress`**: optional exact-build Enhanced native loading text, worker/render handoff and restoration ownership (see [Loading-screen progress](loading-progress.md)).
- **`mods_ui`**, **`mods_menu`**, **`mods_image`** (+ `mods_ui_profile.inc`): the pause-menu Mods tab, its menu model and preview images (see [Mods tab](mods-tab.md)).

### Windows loader details

**Mode and command line**

- Enhanced setup adds `-forcewin32` through command-line getter hooks, the PEB command line, and `commandline.txt` when absent.
- Mode is captured at startup: an executable basename containing "enhanced" or a non-directory `rpf.cache` selects Enhanced. Otherwise `GTA5.exe` selects Legacy; other names probe for a non-directory `GTA5_Enhanced.exe`. Command-line setup and the patch worker share that captured decision.

**Process exit**

- The `ExitProcess` hook first terminates the current process with the supplied exit code, then calls the real `ExitProcess` if termination returns. This forced-exit path can bypass DLL detach callbacks.

**Opens, sizes and attributes**

- Enhanced startup size queries bypass the worker wait; virtual-size reporting starts enabled only for Legacy and is recomputed from the published patches.
- Generated-cache redirects apply only in Enhanced mode through `CreateFileA`/`W`/`2`; Legacy cache opens bypass the patch-worker wait. Attribute queries and `NtCreateFile`/`NtOpenFile` use ordinary stock-cache paths; whole-RPF redirects remain available through those hooks.
- Whole redirects preserve the caller's access/disposition flags.
- Enhanced `rpf.cache` redirection excludes files inside the loader's own patch directories: `State::patch_keys = patch_directory_keys(module_dir)`, both `select_patch_directory` candidates normalized once at startup, and `in_patch_directory` (`cache`), a component-bounded match after `normalize()`, so case, `/` or `\`, doubled separators and `\\?\` or `\??\` prefixes do not matter. That covers the published `SandLoader/cache/rpf.cache`, live sessions' caches below it and the `%LOCALAPPDATA%` fallback. Any other path ending in `rpf.cache` is routed, including an old `.tmp/rpf.cache`.

**Encodings and limits**

- Wide Win32/native path keys use UTF-8; the ANSI command-line buffer uses the ACP.
- Discovery keeps `std::filesystem`'s narrow-path encoding rather than forcing all paths to UTF-8, so non-ASCII filename matching can depend on the host locale. Normalization handles ASCII case; locale-specific byte folding is not applied.
- Wide opens bypass routing above 510 UTF-8 bytes; wide attribute queries above 1022 bytes. Native routes also require at most 1000 UTF-16 code units and 1199 UTF-8 bytes.
- Native counted names are bounded before matching only their prefix preceding the first NUL.

**Reads and mappings**

- Untracked reads preserve the caller's arguments; tracked reads capture the starting offset before waiting and substitute a count pointer only if omitted.
- `CreateFileMappingA`/`W` and `NtCreateSection`/`ZwCreateSection` are intercepted as pure forwarding calls. Their mapped views expose physical, unpatched bytes; no span overlays are applied to them.
- `IO_PENDING` reads are not patched on later completion. `DuplicateHandle`, `NtClose`, direct syscalls and copied function pointers are not intercepted.

**Startup sequence**

- Discovery, command-line setup and main-executable hooks run synchronously during attach. The patch worker then hooks other loaded modules, starts polling, builds archives/cache, and publishes the completed patch state. Mod scanning therefore contributes to DLL load time; attach does not wait for the worker.
- Completed patch vectors are published atomically. If the worker has not finished within 200 seconds, waiting reads fall back to unpatched I/O.
- Eligible late modules are patched directly from their load notification, while the fallback poller ends after 120 passes with 500 ms sleeps. The notification callback calls other-module APIs, which Microsoft warns against in [LdrDllNotification](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification) callbacks. Fixture success on one host is not a guarantee for other Windows builds.

## Process lifetime and outputs

The Windows loader pins itself and retains its state until process exit because installed imports and notification callbacks reference its code. It writes `SandLoader.log` beside the loader DLL. It does not modify stock RPFs or the stock `rpf.cache`. Patched cache output goes to `SandLoader/cache/rpf.cache` beside the loader DLL, falling back to `%LOCALAPPDATA%/SandLoader/cache` if its `.w` open probe fails. Once a directory is selected, a cache write/commit failure publishes no cache path and does not retry another directory.

Standalone `build_patches` callers:

- may provide the module directory as the third argument; omission uses their supplied game root;
- may supply the captured Enhanced/Legacy decision as an optional fourth argument; without it, standalone builders infer mode from the cache/executable-file probes;
- may pass an optional fifth `Trace` argument to receive live progress events; an absent or throwing sink does not change the resulting patches or diagnostics.

Enhanced mode can append `-forcewin32` to the executable's `commandline.txt`.

## Redirect suffix ordering

Overlapping redirect suffixes follow MSVC `std::unordered_map` iteration rules, including bucket collisions and rehashing. Exact duplicate keys update their destination in place. Adding unrelated redirects can change an overlapping suffix's winner; longest-path and last-scanned-path priority are not general rules. This ordering depends on the MSVC STL, verified with toolset 14.44.35207. The core tests pin bucket counts, complete iteration-order fingerprints and winning redirects across four growth thresholds; rerun them after changing toolchains.
