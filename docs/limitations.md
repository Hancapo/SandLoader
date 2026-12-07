# Resource scope and remaining work

## Supported resources

Opaque RSC7 replacement/addition is supported for resources already matching the target (RSC7 version, `resource_version` in `rpf`):

| Extension | Legacy | Enhanced | Edition told apart by |
| --- | --- | --- | --- |
| YTD | 13 | 5 | version |
| YDR/YDD | 165 | 159 | version |
| YFT | 162 | 171 | version (Legacy 160 is converted too) |
| YPT | 68 | 71 | version (never converted) |
| YCD | 46 | 46 | clip dictionary runtime header (bridge) |
| YBN | 43 | 43 | bound header word (bridge) |
| YMAP/YTYP | 2 | 2 | embedded META struct infos (bridge) |
| YNV | 2 | 2 | navmesh header word (bridge) |
| YND | 1 | 1 | path region header word (bridge) |

- The full resource prefix/payload and flags are preserved; no deep asset validation is performed.
- On Legacy every file with its edition's version is used as it is.
- YBN/YNV/YND replacements and additions are resource entries.
- On Enhanced, Legacy YTD/YDR/YDD/YFT and every YCD/YBN/YMAP/YTYP/YNV/YND go through `SandLoaderConvert.dll` when it is installed (see [Legacy asset conversion](conversion.md)).
- Rejected: unsupported extensions; generation mismatches that are not converted (always on Legacy; YPT; no bridge; `[Loader] ConvertLegacyAssets=0`; a failed conversion); YCD the bridge has not verified; a failed YBN/YNV/YND conversion; malformed headers; and replacement sizes reaching the reserved `0xFFFFFF` sentinel.
- Without conversion (no bridge, setting off) YBN/YMAP/YTYP/YNV/YND are used as they are.
- Stock large-resource sentinel payloads can be copied during nested rebuilds.
- YTD/YDR/YDD/YFT/YPT/YCD/YBN/YNV/YND entries select resource handling by extension. YMAP/YTYP with an RSC7 prefix select resource handling; unresourced PSO files remain binary.
- Other added files remain raw binary even with an RSC7 prefix (archives packed from [unpacked DLC packs](loose-dlc.md) instead store every RSC7 file as a resource entry).
- YMAP/YTYP file patching does not create map manifests automatically; live scene reload covers only the cases in [Live map switching](live-maps.md) and the related live paths.

`handling.meta` merging is not supported; `handling.meta` is replaced as a whole file.

## Remaining work and caveats

- Unsupported builder operations produce diagnostics rather than a fake successful patch.
- Full in-game compatibility testing has not been performed. Read-only checks against the installed archives verify discovery and cryptography, not complete runtime behaviour.
- Addition rules can produce an unaligned name heap; the strict FiveFury.NET reader rejects that output. Empty directories with `firstChild` zero keep a root-displacement edge case. Their native regression tests pin the current behaviour; they do not guarantee that every resulting archive is valid.
- Converted assets have not been tested in game (see [Legacy asset conversion](conversion.md#fidelity)).
- Most experimental live paths are verified by host tests only; see the Limits section of each live switching document.
