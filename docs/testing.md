# Testing

## Running

```powershell
./build.ps1                                   # builds everything, including tests
ctest --preset release                        # run all suites (Release)
ctest --preset release -R "sandloader_live_"  # run a subset by regex
ctest --test-dir build -C Debug               # after ./build.ps1 -Configuration Debug
```

Assertions stay enabled in Release test builds. Runtime suites that load the built ASI run serially with timeouts.

The default suites create only synthetic data: runtime fixtures under `build/runtime-fixture` (and similar per-suite folders under `build/`), and unique core fixture directories under the user's temporary directory. The core test prints its fixture path for independent decoding. All suites use synthetic crypto material (the `sandloader_crypto` suite sets it up as a CTest fixture); they do not need the optional NG material file. No game process is executed.

## Suites

### Core library

- **sandloader_core**: routing, XML, compression, malformed/unsupported input rejection, overlapping reads, virtual EOF, nested rebuilds, descendant relocation, duplicate additions, metadata conflicts, TOC-space fallback and automatic XML patches; whole-RPF suffix conflicts, duplicate redirect updates and rehash ordering (MSVC bucket counts and iteration-order fingerprints); aliased payload storage, repeated deferred overrides, metadata rollback, addition ordering and header-space limits, stored-name handling without path cleanup.
- **sandloader_crypto**: AES known-answer block/tail tests, synthetic NG round trips and length selection, encrypted payloads, whole-archive and nested NG rekeying, AES TOC building, deep Enhanced OPEN/AES/NG additions with cached tables, unavailable-material rejection, and import-probe failure injection into AES/CNG calls (surviving sibling edits, partial output, status handling).
- **sandloader_discovery**: aligned/chunk-boundary key scanning, missing fingerprints, locked-file fallback, executable fallback order, AES-only overrides, material decoder bounds/tails, automatic inverse derivation and invalid-table rejection. Also hosts the optional installed-game checks below.
- **sandloader_compression** / **sandloader_compression_fallback**: pinned upstream Zopfli bytes, empty input, a master-block boundary, a nested replacement that fits its compressed slot; link-time Zopfli failure injection exercising the real miniz fallback.
- **sandloader_cache**: prefix/slot matching, a known-answer integrity test vector, Enhanced nested growth/additions, output directory and probe fallback, cache commit, stock preservation, publication failure without stale-cache adoption, archive-group ordering and precedence, partial cached TOCs, generated XML output, and patch-directory candidates / `in_patch_directory` matching.
- **sandloader_resource**: opaque replacement/addition, generation rejection, whole-file `handling.meta` replacement, nested replacement precedence, empty-entry rebuilding, partial rollback, entry-encoding isolation, and YMAP/YTYP replacements/additions with binary PSO preservation.
- **sandloader_build_cache**, **sandloader_settings**, **sandloader_live_cleanup**, **sandloader_raw_io**, **sandloader_rpf_view**, **sandloader_package_state**, **sandloader_visual_settings**: the persistent build cache and file-identity store, INI parsing, live session cleanup (PID reuse, locks, links), raw I/O helpers, RPF views and standalone exports, package state, and `visualsettings.dat` parsing.

### Packages, loose DLC and rebuilt archives

- **sandloader_packages**: the `SandLoader/mods` layout (game folder and default INI, stranded old mods), manifest validation, images, resource exclusion, enable/priority settings, exact-target and whole-ancestor conflicts, DLC discovery and canonical archive matching.
- **sandloader_package_archives**: physical/cached TOC composition, nested relocation, source labels, DLC generation and atomic rejection on failure. Also hosts an optional installed-game check.
- **sandloader_loose_dlc**: unpacked packs (nested folders, resources, empty files, packed nested archives) become registered NG archives that read back exactly; identical rebuilds, reuse, rebuild and pruning; failure isolation; per-file priorities and whole-RPF masking; `LooseDlc=0`.
- **sandloader_rebuild**: OPEN/plain/AES/mis-keyed NG archives rebuilt with NG tables (nested levels, `.ysc` and flagged payloads, NG payloads kept exactly), a ~96 MiB archive with bounded memory, AES-only material, `rebuild_wanted`, reuse/pruning/keys, withholding with `SL590`, and fake-bridge conversion of Legacy members.
- **sandloader_convert**: conversion against `tests/fake_convert.cpp`, a deterministic stand-in with the same ABI: replaced entries and additions, unchanged files, failure isolation (`SL196`), cache reuse, `Persistent=0`, missing bridge, `ConvertLegacyAssets=0`, ABI mismatch, a faulting bridge (SEH guard), a bridge in the old location, unpacked DLC packs, and the YBN/YMAP/YTYP/YNV/YND rules on both editions.
- **sandloader_convert_real**: when `./build.ps1` built `SandLoaderConvert.dll`, converts FiveFury-generated Legacy fixtures of all ten formats, checks each output's Enhanced version and flags, re-reads outputs, round-trips the last five formats byte for byte, and checks error handling. Skipped (exit 77) when the bridge or fixtures were not built.
- **sandloader_check_tool**: SandLoaderCheck listing, conflicts, unpacked DLC packs, rebuilt/withheld archives, conversion counts, bridge presence, the old-mods warning, and `--deep` packing, rebuilding and conversion.
- **sandloader_install** (PowerShell, `tests/install_tests.ps1`): stages the package and checks the zip; installs, purges and uninstalls; upgrades an install made before the `SandLoader` folder; packages and installs with and without the optional bridge.

### Map data and live switching

- **sandloader_map_data**: YMAP/YTYP/`_manifest.ymf` readers (META and PSO), MLO instances, `script_managed()`, the same-instance rule, and YBN bounds (synthetic and FiveFury-written fixtures, Legacy and Enhanced, box/class rules and refusals).
- **sandloader_live_interiors** / **sandloader_live_change_sets**: new-interior and DLC map change-set classification on real package trees (a qualifying pack plus one case per refusal), byte-identical generated packs in both Enabled states, registration and proxy reservation, and the fallback when the hooks are not armed.
- **sandloader_native_map_transaction**: the live map/collision transaction with fake natives: plans for changed/unchanged/new/removed/renamed members, capability checks, unload/drain/rebind/restore ordering, interior wait/hold, timeouts, rollback and rebind retry.
- **sandloader_native_interiors** / **sandloader_native_change_sets**: proxy pool decoding and layout, the override map, blockers, the on/off switches with fake natives (ordering, pending, timeouts, rollback, watch), level-init activation, change-set hooks and the guard/arm fallbacks.
- **sandloader_native_package_runtime**, **sandloader_live_files**, **sandloader_live_visual**, and the other **sandloader_native_\*** suites (mounts, archive, streaming, work, settings, settings batch, modifiers, clouds, cloud archive, archetypes, map types, visual transaction): the live package runtime, file routes and snapshots, and each native consumer against fake game structures.

### UI

- **sandloader_mods_ui_bridge**, **sandloader_mods_menu**, **sandloader_mods_image**: the Mods tab model, rows and restart-only markers, and preview decoding limits.
- **sandloader_loading_progress**: text ownership, suspension/resumption, replacement controls, concurrent status publication, bounded labels, builder file/stage events and rejection of an unsupported executable hash.

### Runtime (built ASI in fixture processes)

- **sandloader_runtime**: loads the built `.asi` through `LoadLibrary` and checks IAT open/read hooks, whole redirects, startup redirects while the worker is held back, virtual EOF and cursors, OVERLAPPED reads, NT handles and query sizes, late modules, module selection, mapping/section forwarding, encodings and path limits, and log sampling.
- **sandloader_enhanced_runtime**: cache-open redirection with the ASI in a separate directory, command-line getter/PEB changes, appended RPF reads, attach-time physical sizes, exclusion of the loader's own caches, and stale live session cleanup.
- **sandloader_dlc_{unwatched,watched,explicit,whole,crypto-missing,stranded}**: generated DLC XML through hooked reads after worker completion, including missing crypto material and mods left in the old `GAME/mods`.
- **sandloader_loose_dlc_runtime** / **sandloader_rebuild_runtime**: serving a generated loose DLC pack and an NG-rebuilt archive (or withholding a broken one) through hooked opens and attributes.
- **sandloader_package_runtime_{success,failure}**: composed or stock data through `CreateFileA`/`W`/`2` and `NtCreateFile`/`NtOpenFile`, including settings beside an ASI installed separately from the host executable.
- **sandloader_exit**: self-termination and the `ExitProcess` fallback in isolated child processes.

## Optional checks against an installed game

These are read-only: game files and keys are never written, and outputs stay under `build/`. Run them from the `build` directory. `GAME_ROOT` is your game folder.

### Discovery and crypto

```powershell
./Release/sandloader_discovery_tests.exe GAME_ROOT
```

Exercises automatic discovery, so it needs a build with embedded NG material and no `SandLoader.keys` overrides. Checks all 101 NG key selections and decrypts/re-encodes the stock `update/update.rpf` TOC byte for byte. It also builds a `dlclist.xml` override with a harmless XML comment, overlays the resulting TOC and payload, and checks the decoded bytes. Enhanced mode verifies the corresponding entry in the generated cache and reproduces the stock cache's integrity digest byte for byte. The stock TOC/XML are reread unchanged. Outputs stay under `build/discovery-fixtures`.

### Installed mods workload (Enhanced)

```powershell
./Release/sandloader_discovery_tests.exe GAME_ROOT --mods
```

Discovers `GAME_ROOT/SandLoader/mods` and builds into `build/discovery-fixtures/installed-mods`. It reads the resulting cached TOCs, overlays archive payloads, decrypts/decompresses binary overrides and compares them with their loose source files, including generated XML; checks untouched entry metadata, cache integrity, whole-archive route targets and their TOCs; and rereads the stock cache/TOCs unchanged. `verification.log` records the build and each verified payload. It currently requires top-level binary overrides and does not establish runtime streaming compatibility.

### Installed named packages

```powershell
./Release/sandloader_package_archive_tests.exe GAME_ROOT
```

For packages with top-level binary overrides and whole nested RPF additions (such as VisualV). Builds into `build/package-installed-fixture` and compares each decoded payload against its mod file, using the expanded cached TOC.

### Independent FiveFury.NET verification

Using an existing managed FiveFury.NET assembly (put the command on one line in PowerShell):

```powershell
dotnet run --project tests/fivefury/VerifyFixtures.csproj -p:FiveFuryAssemblyPath=PATH/TO/FiveFury.dll -- CORE_FIXTURE_DIRECTORY BUILD_DIRECTORY
```

Reads the actual C++ output through FiveFury.NET: relocated nested data, untouched descendants, fitting overrides, stale relocation metadata, TOC fallback and generated DLC XML. The optional `BUILD_DIRECTORY` argument also verifies the C++ NG cipher output, the AES archive and grown/rebuilt NG archives using synthetic tables. An optional third `GAME_ROOT` argument independently discovers and decodes material with .NET primitives, then validates the native test ciphertext and reads the stock TOC. Only this `GAME_ROOT` check needs the local NG material file (`src/data/ng-material.bin`, not distributed); the verifier builds and runs its other checks without it. It does not claim strict-reader compatibility for additions with duplicate names or unaligned expanded name heaps; existing aligned name heaps are preserved during replacements/rebuilds.

For live package standalone exports, run `sandloader_package_state_tests` from the build directory (after the crypto fixture), then pass its printed fixture directory:

```powershell
dotnet run --project tests/fivefury/VerifyFixtures.csproj -p:FiveFuryAssemblyPath=PATH/TO/FiveFury.dll -- --standalone-rpf FIXTURE_DIRECTORY
```

This independently verifies root/nested OPEN, AES and NG archives whose added entries originally existed only in `rpf.cache`.

SandLoader.asi is native C++; FiveFury.NET is compiled only into the optional `SandLoaderConvert.dll` bridge and is otherwise a verification dependency.

### Verified game builds

The read-only checks passed against these executables:

| Executable | SHA-256 |
| --- | --- |
| `GTA5.exe` | `677e4e355cfbdb13273b1d992407e3c261b3a108dc4dd5c8a0c4c1da651802e5` |
| `GTA5_Enhanced.exe` (1.0.1158.16) | `69da07ff67d05e9ded11289e597e8b8dc5855b0a429c085f37d148dc267cb2c5` |
