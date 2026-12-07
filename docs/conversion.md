# Legacy asset conversion

On Enhanced, a mod resource whose RSC7 version is the Legacy one for its extension (YTD 13, YDR/YDD 165, YFT 162 and the older 160, YPT 68) is converted to Enhanced before the builder uses it, everywhere the version check applies: replaced resource entries and resource additions in stock archives at any nesting depth, package composition, and unpacked DLC pack members.

## Formats that share a version

Some formats have the same RSC7 version in both editions. Every Enhanced instance of them goes to the bridge, which tells the editions apart:

- **YCD** (46): by the clip dictionary's runtime header. Legacy ones are converted; Enhanced ones come back unchanged and are then accepted.
- **YBN** (43): bound header word of the root bound (FiveFury `BoundHeaders.Infer`; an unknown word is an error).
- **YNV** (2): navmesh header word (`0x4061E7E8` Legacy, `0x406D2160` Enhanced).
- **YND** (1): path region header word (`0x406203D0`/`0x4061E3B0` Legacy, `0x407466E0` Enhanced).
- **YMAP** (RSC7, 2): the META struct infos embedded in the file. Enhanced `CEntityDef`/`CMloInstanceDef` carry a `padding0` field at 124 that Legacy lacks. Enhanced when every such struct present has it, Legacy when one lacks it, unchanged when the file embeds none (no entities: the layout is the same in both editions).
- **YTYP** (RSC7, 2): the same, over `CEntityDef`/`CMloInstanceDef` and the archetype structs (`CBaseArchetypeDef`/`CTimeArchetypeDef`/`CMloArchetypeDef`, `padding0`/`1` at 136/140).

YMAP/YTYP go to the bridge also when the stock entry is binary, since their entry kind follows the content. PSO and other non-RSC7 YMAP/YTYP are not handed over and keep their binary handling. A YMAP/YTYP whose struct infos lack `padding0` although the game wrote it would be rewritten with `padding0 = 0`, which is the value the padding has anyway (the real-bridge test checks that Legacy -> Enhanced -> Legacy reproduces each fixture byte for byte).

## Rules

- Without conversion (no bridge, an unusable one, `ConvertLegacyAssets=0`) YBN/YMAP/YTYP/YNV/YND are used as they are.
- A conversion the bridge reports as failed rejects a YBN/YNV/YND like any other file (`SL196`).
- A YMAP/YTYP whose conversion fails keeps its original file (`SL196` says "the original file is used unconverted"), so one map FiveFury cannot rewrite never drops a whole package composition.
- Legacy builds convert nothing (only Legacy -> Enhanced is in scope; the ABI still carries the target).
- Files inside whole archives a mod supplies, and loader-generated records, are used as they are, except when such an archive is [rebuilt for Enhanced](enhanced-rebuild.md), which converts its Legacy members.
- Mod files are never rewritten; conversion happens in memory and results go to the build cache.

## Bridge

`converter/SandLoaderConvert.csproj` + `converter/Exports.cs`: a NativeAOT shared library (win-x64) over the managed FiveFury.NET library, shipped as a separate optional file with its own ABI. It has ProjectReferences to `FiveFury/FiveFury.csproj` and, with the same build properties, its CommonFury submodule project (so both resolve to one build). It references nothing else and does not use FiveFury.Native.

C ABI (`include/sandloader/sl_convert.h`, cdecl, no handles, no per-thread state; `static_assert`s pin the widths):

```c
uint32_t sl_convert_abi(void);   // 2
int32_t  sl_convert(uint32_t kind, uint32_t target, const uint8_t* data, uint64_t size,
                    uint8_t** out, uint64_t* out_size, char* error, uint32_t error_capacity);
void     sl_convert_free(uint8_t* p);
```

- `kind` 1..11 = YTD, YDR, YDD, YFT, YCD, YPT, YBN, YMAP, YTYP, YNV, YND; `target` 0 Legacy / 1 Enhanced.
- Result `1` converted, `0` unchanged (already the target edition, a YMAP/YTYP with no edition-specific struct, or YPT: FiveFury.NET has no YPT support, so YPT is never converted and is rejected with that message), `-1` error.
- `error` receives NUL-terminated UTF-8, truncated to the capacity.
- Adding kinds 7..11 raised the ABI to 2. Any new kind or changed value bumps it, so a bridge from another build is rejected when it is loaded (`SL197`) instead of failing file by file.
- The bridge reads each file with its edition inferred from the file (`X.Read(data)`; for YMAP/YTYP `MetaFile.Read` for the struct infos, then `Ymap`/`Ytyp.Read`) and writes it with `X.Write(target)`. Calls are serialized with a lock and every managed exception is caught inside the export. Output is allocated with `NativeMemory` and released by `sl_convert_free`.

## Loading

`src/core/convert` loads the bridge lazily, on the first conversion that misses the cache, on the build worker (never in `DllMain`), from `SandLoader/SandLoaderConvert.dll` beside `SandLoader.asi` (`layout::converter` of the INI's folder; live package builds and SandLoaderCheck use the same location; a copy directly beside the ASI is ignored), by full path with `LoadLibraryExW(LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)`.

- The three exports must exist and `sl_convert_abi` must return `SL_CONVERT_ABI` (2); otherwise the bridge is rejected without any `sl_convert` call.
- One loaded bridge per path serves the whole process and is never unloaded (a NativeAOT runtime cannot be).
- Calls are also serialized on the native side and run under an SEH guard: a fault inside the bridge fails that file, disables the bridge for the rest of the process (`SL197`) and never takes the game down. Managed failures arrive as `-1` with a message.

## Cache

Every outcome (converted bytes, unchanged, failed with its message) is an entry of the persistent build cache (`SandLoader/cache/buildcache`; one status byte, then the bytes or message), keyed by SHA-256 over `convert_format`, the bridge ABI, the SHA-256 of `SandLoaderConvert.dll` (from the file-identity store, so it is not rehashed per launch), kind, target, and the input's content SHA-256 and size.

Inputs are recognised through the file-identity store, so a warm launch reads only their 16-byte RSC7 headers and never loads the bridge; a changed file or a new bridge build converts again. A missing bridge, the setting off, an ABI mismatch and faults are not cached. With `[Cache] Persistent=0` conversions run on every launch (same output).

## Limits and failure isolation

- Inputs above 128 MiB are not converted. Output must be an RSC7 file of the expected Enhanced version below 16 MiB (the RPF7 `0xFFFFFF` sentinel), or the conversion fails.
- A failed conversion (`WARN SL196`, also on cached results) rejects only that file: an archive entry keeps the stock data (the diagnostic names the reason); in package mode a rejected entry still rejects the whole composition (atomic), including YBN/YNV/YND the bridge fails on; an unpacked DLC pack with that member is skipped (a YCD or YMAP/YTYP is stored unconverted instead). A YMAP/YTYP the bridge fails on keeps its original file.
- Without the bridge or with `[Loader] ConvertLegacyAssets=0`, Legacy YTD/YDR/YDD/YFT/YPT/YCD are rejected and YBN/YMAP/YTYP/YNV/YND are used as they are, plus one `WARN SL197` line (missing/unusable bridge) or the `SL107` summary (`bridge=disabled`).
- `SL106` lists each fresh conversion; `SL107` summarizes files, conversions, cache hits, failures and the bridge state.

## Building the bridge

`./build.ps1` publishes the bridge when the .NET SDK (10) and FiveFury.NET are found (`-NoConverter` skips it; CMake and the C++ build never need it). FiveFury.NET location: `-FiveFuryDir <checkout>`, else the `SANDLOADER_FIVEFURY_DIR` environment variable, else `%USERPROFILE%/Documents/FiveFury.NET`. For direct builds use the MSBuild property `FiveFuryDir`:

```powershell
dotnet publish converter/SandLoaderConvert.csproj -c Release -p:FiveFuryDir=<checkout>
```

- All .NET outputs go to `build/converter` (`ArtifactsPath`); nothing is written into the FiveFury.NET checkout, and its optional native texture/audio CMake builds are switched off.
- The DLL is copied to `build/<Config>/` with `licenses/fivefury.txt` and `commonfury.txt`.
- A small tool (`tests/convert-fixtures`) writes synthetic Legacy fixtures through the FiveFury.NET API for `sandloader_convert_real`.
- Without the bridge the staged copy is removed, so a `-Package` release never carries a stale one.

## Size

4,306,432 bytes built from FiveFury.NET `8c2e7e3`, which embeds its shader catalogs as 66 KB of compact binary data (FiveFury.Native's general DLL is about 7.7 MB). The size follows the FiveFury.NET checkout; same settings, by commit:

| FiveFury.NET | YTD/YDR/YDD/YFT/YCD | + YBN/YMAP/YTYP/YNV/YND |
| --- | --- | --- |
| `fe0b373` (4.06 MB JSON catalogs) | 5,644,800 | 6,607,360 |
| `8c2e7e3` (66 KB binary catalogs) | 3,343,360 | 4,306,432 |

- The five added formats cost about 963 KB either way. One at a time (`fe0b373`): YBN +8.7 KB (the bound code is already there for YDR/YFT), YND +71 KB, YNV +90 KB, YMAP +660 KB, YTYP +705 KB, YMAP and YTYP together +804 KB (FiveFury's META graph reader/writer, map and archetype schemas, extension codecs; `Ymap`/`Ytyp.Read` keep the PSO reader reachable too).
- Measures: `OptimizationPreference=Size`, `InvariantGlobalization`, `UseSystemResourceKeys` (framework exception texts become resource keys), `StackTraceSupport=false`, EventSource/debugger/metrics/metadata-updater support off, no reflection or JSON use in the bridge, only the ten formats referenced (trimming drops FiveFury's audio, archive and other code). Without these switches the five-format bridge was 9.27 MB (`fe0b373`).
- A FiveFury.NET that still embeds its Legacy and Enhanced shader catalogs (needed for drawable conversion) as indented JSON gets them compacted: `converter/FiveFury.SandLoader.targets`, injected only into this build of FiveFury (`CustomAfterMicrosoftCommonTargets`), embeds the same catalogs with the whitespace between tokens removed (every token unchanged; 4.06 -> 2.38 MB, so 7.32 -> 5.64 MB at `fe0b373`). With binary catalogs it changes nothing.
- ILC map at `fe0b373`, five formats: shader catalogs 2.38 MB, native code 1.49 MB (CoreLib about 0.6 MB, FiveFury about 0.54 MB, LINQ 0.18 MB, System.Text.Json reader for the catalogs), type descriptors 0.70 MB, dehydrated runtime data 0.59 MB, preinitialized statics 0.23 MB, GC info 0.20 MB.
- Trimming/AOT warnings: none (`TreatWarningsAsErrors`; FiveFury and CommonFury are `IsAotCompatible`).

## Fidelity

Conversion is whatever FiveFury.NET's readers and writers produce (shader mapping through its catalogs, vertex layouts, texture descriptors); SandLoader checks only the RSC7 header and version of the result. Converted assets have not been tested in game. Neither has it been verified that the Enhanced game rejects (or misreads) unconverted Legacy YBN/YMAP/YTYP/YNV/YND, i.e. how much the conversion of those five is actually needed.
