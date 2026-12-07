# Loose (unpacked) DLC packs

A new DLC pack may be shipped unpacked, with folders standing for archives:

```
SandLoader/mods/<mod>/update/x64/dlcpacks/<pack>/dlc.rpf/setup2.xml
SandLoader/mods/<mod>/update/x64/dlcpacks/<pack>/dlc.rpf/content.xml
SandLoader/mods/<mod>/update/x64/dlcpacks/<pack>/dlc.rpf/x64/vehicles.rpf/<files>
```

## Discovery

`collect_loose_dlc` (`src/core/loose_dlc`) runs after priority resolution, i.e. after whole-RPF masking.

- Every resolved record inside an archive at `.../dlcpacks/<pack>/<name>.rpf` (component-bounded) whose outer archive is neither in the game folder nor supplied whole by a selected record moves from `Discovery::overrides` into `Discovery::loose_dlc`.
- Files of several mods merge per file by the normal priority rules (`CONFLICT` lines name the winner).
- A higher-priority packed `dlc.rpf` hides the unpacked files; a lower-priority one stays the base and the unpacked files edit it.
- Edits to stock archives, including stock DLC packs, are unaffected.
- Buildable packs join `dlc_packs`, and `update/update.rpf` is watched for the generated `dlclist.xml`/`gameconfig.xml`, also in loose-only discovery (unlike the DLC-only whole-redirect case). The pack's outer path leaves the watched set.

## Packing

`build_patches` packs each pack before XML generation into `<patch directory>/loosedlc/<first 32 hex of key>/dlc.rpf` (`select_patch_directory`, i.e. `SandLoader/cache/loosedlc`; `BuildCacheOptions::loose_dlc_directory` overrides it). The hooks serve it for the game's `.../dlcpacks/<pack>/dlc.rpf` exactly like a packed whole redirect (Win32/NT opens and attributes; these lookups wait for the worker).

Archive layout:

- RPF7, entries breadth-first, each directory's children sorted by lowercase name.
- File names first in the 16-byte-padded name table (16-bit file name offsets).
- Payloads sector-aligned in entry order with no gaps; final size padded to 512 bytes; no timestamps.
- `<name>.rpf` folders become nested archives recursively (binary, uncompressed, unencrypted entries, up to 32 levels). A packed `<name>.rpf` file inside the pack is stored verbatim.
- Every RSC7 file becomes a resource entry (stored size and page flags from its header). YTD/YDR/YDD/YFT/YPT/YCD/YBN/YNV/YND must be RSC7, and the gated extensions (`resource_version` in `rpf`, shared with archive edits) must have this generation's version.
- On Enhanced, Legacy members are converted first (see [Legacy asset conversion](conversion.md)). A member that stays unconverted skips the pack, except:
  - a YCD, which is then stored as it is;
  - a YBN/YMAP/YTYP/YNV/YND when conversion is unavailable (no bridge, setting off), which is stored as it is too.
  
  A failed conversion of one of those skips the pack, except a YMAP/YTYP, which is then stored unconverted.
- Other files are raw binary entries; nothing is compressed.

The output is streamed from the inputs to a unique temporary file (converted members are written from memory, so they are held while the pack is built), length-checked, SHA-256 hashed and renamed. A `build.txt` record (format, key, archive, bytes, sha256) is written the same way afterwards.

The key hashes `loose_dlc_format`, the archive path, the mode, `Crypto::material_digest()` and every member's pack path, size and content SHA-256 (from the file-identity store), plus each conversion candidate's conversion cache key (bridge identity and setting included), so a reused pack never loads the bridge. With `[Cache] Persistent=1` an unchanged key whose recorded output still matches its size and digest is reused without rebuilding; with `Persistent=0` every launch rebuilds (identical bytes). Folders of other keys are pruned. Live package generations reuse the startup folder.

## Encryption

Both directory tables of every generated archive are NG, keyed like stock archives by the archive's own file name and length (`dlc.rpf` and the complete file size; nested ones by their entry name and size). Payloads are not encrypted.

Why NG: on retail Enhanced 1.0.1158.16 the tag decryptor (`GTA5_Enhanced.exe` 0xAAADC0) hits an INT3 on an OPEN marker, while the TOC reader (0x10FCB0) decrypts entry tables unconditionally on a cache miss; Legacy's packfile reader decrypts tables unconditionally as well. OPEN (and plain) tables are therefore not an option on either generation. When `rpf.cache` has no record, 0x10FCB0 reads the tables through the archive device, with the key from the name hash plus the device's declared length (0x10F210), and the name must equal the logical leaf (hence the `dlc.rpf` file name inside a key folder). NG archives not listed in `rpf.cache` are registered by the Enhanced game, so no `rpf.cache` entry is generated.

NG needs the NG material (see [Crypto material](crypto.md)); without it the pack is skipped.

Not tested in game: the DLC mount path on either generation (`setup2`/`content` processing, `-forcewin32` device choice, which this build enables whenever a loose pack exists) and whether Enhanced has another `rpf.cache`-only expectation for DLC archives.

## Limits and failure isolation

A pack that cannot be built is skipped with `WARN SL195` naming the pack, left out of `dlclist.xml` and reported in `BuildResult::loose_dlc_failures`. It is never a package-composition failure. Causes:

- a bad or non-RSC7 resource, or a version mismatch that is not converted;
- a resource of 16 MiB or more, a file over 4 GiB, archive data beyond the 23-bit sector range, more than 64 KiB of file names in one archive;
- NG material missing;
- I/O errors.

Layout problems (the same path as file and folder, a packed and an unpacked `<name>.rpf` at once, nesting deeper than 32, a pack name with XML metacharacters) are found at discovery and skip the pack the same way.

- `[Loader] LooseDlc=0` skips every unpacked pack (`SL195`) without registering it.
- Sanity warnings (`SL194`) never stop the build: `setup2.xml` or `content.xml` missing at the pack root, and `content.xml` `RPF_FILE` entries on the pack's own device (`setup2.xml` `deviceName`; `%PLATFORM%` = `x64`) naming an archive the pack lacks.

## Live toggles and SandLoaderCheck

Unpacked packs are not live-toggleable: the package capability check reports "Restart required: unpacked DLC pack `<pack>`", except a pack that is a qualifying new interior (see [Live interior switching](live-interiors.md)) or a qualifying DLC map change-set pack such as `the_goat` (see [Live DLC map switching](live-dlc-maps.md)). Both kinds are also built and registered while their package is disabled.

SandLoaderCheck lists unpacked packs with file/nested-archive counts and warnings; `--deep` packs them in its temporary folder.
