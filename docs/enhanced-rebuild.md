# Packed archives rebuilt for Enhanced

Mods made for the old game (Legacy, OpenIV) often ship archives with OPEN (unencrypted) tables. Legacy with OpenIV's loader reads them; Enhanced does not. On Enhanced 1.0.1158.16 a served OPEN `dlc.rpf` debug-breaks the game (`0x80000003` at `GTA5_Enhanced.exe+0xAAAE6C`, registers holding `'RPF7'` and `'OPEN'`; observed with a real Legacy map mod, Nuketown).

How Enhanced reads archive tables:

- The only TOC parser (0x10FCB0) NG-decrypts the entry table for every tag, and `DecryptByTag` (0xAAADC0) breaks on any tag but AES (`0x0FFFFFF9`/`5`/`1`, and `0`) and NG. Tag `0` gets AES names and NG entries, so plain archives fail too.
- The script streamer NG-decrypts every `.ysc` whenever the archive's tag is nonzero (0x1279130/0x1278560).
- Per-file reads (0x110D60) decrypt compressed entries whose encryption word is nonzero with the archive's tag.

## What is rebuilt

On Enhanced, `build_patches` inspects every whole archive a mod supplies (any `<name>.rpf` file: a top-level record always, a nested whole record in package mode, where composition reads it) and every nested archive inside it (uncompressed `<name>.rpf` binaries with an RPF7 header, recursively, 32 levels). `rebuild_reason`/`rebuild_archive` (`include/sandloader/loose_dlc.hpp`, `src/core/loose_dlc`, sharing the loose-DLC writer) rebuild it when any level has:

- OPEN (`0x4E45504F`) or plain (`0`) tables;
- NG tables that do not decode for the name and size it will be served under (the root: the requested leaf, e.g. `dlc.rpf`, and the file size; nested: entry name and size). The other 100 key slots are tried to read them (renamed or resized archives);
- AES tables: `DecryptByTag` handles the AES tags, but `ReadToc` NG-decrypts the entry table for every tag (0x10FF08), so AES entries come out scrambled. This follows from the game code; no AES mod archive has been run in game.

Correctly keyed NG archives are served as they are. An NG level inside an archive that is rebuilt for another reason is rebuilt with NG tables too.

With AES-only or NG-only material, a level whose tables need the missing material is not inspected and the archive is served as it is (so is one with another tag, such as the AES variants `0x0FFFFFF5`/`0x0FFFFFF1` the game also accepts). An OPEN archive cannot be rebuilt without NG material and is withheld.

## How it is rebuilt

- Every entry index, directory range, name and name offset (the name table is only padded to 16 bytes), kind, size, compressed size, encryption word and resource flags are kept.
- Payloads are laid out again sector-aligned in entry order (empty ones get offset 0). Unchanged payloads are copied from the mod's file in 1 MiB chunks.
- Nested archives are rebuilt recursively, each keyed by its own entry name and new size; both tables of every level are NG for the served name and size.
- Payload encryption follows the game and FiveFury.NET (`RpfReader`/`RpfWriter`): a compressed binary with a nonzero encryption word, or a `.ysc` resource, is encrypted with the archive's tag, keyed by its name and size (the 24-bit stored-size field for resources).
  - From an OPEN/plain level such payloads are plaintext and get NG-encrypted.
  - From an AES level they are AES-decrypted first.
  - From an NG level they are kept byte for byte (their key does not depend on the archive).
  - Uncompressed binaries are never encrypted, whatever their encryption word.
- Legacy resource members are converted exactly like an unpacked pack's (`Converter::convert` on the member's bytes, same rules for YCD/YBN/YMAP/YTYP/YNV/YND, `ConvertLegacyAssets`, converter cache). A gated resource left at a Legacy version fails the rebuild (a large resource, stored size `0xFFFFFF`, is version-checked on header bytes 4 and 6 only, as bytes 5 and 7 hold its size).
- `BuildCacheOptions::rebuild_keep_unconverted` (no INI key; off) keeps such members as they are instead (counted as unconverted in `SL500`; part of the key). This matters for real packs: in the Nuketown pack 137 of its 1,749 Legacy members fail in the current bridge (61 YFT `yft.unmodeled_data`, 76 YBN BVH quantization/triangle area) and two YTDs exceed 16 MiB, so under the unpacked-pack rule the whole archive is withheld.
- Converted and re-encrypted members go to a temporary spill file beside the output, so memory holds one member at a time.

## Output and reuse

Output: `<patch directory>/rebuilt/<first 32 hex of key>/<leaf>` (`SandLoader/cache/rebuilt`; `BuildCacheOptions::rebuilt_directory` overrides it), written through a unique temporary file, length-checked, SHA-256 hashed and renamed. A `build.txt` record (format, key, archive, bytes, sha256, converted) follows.

The key hashes `rebuilt_archive_format`, the archive path, the input's size and SHA-256 (file-identity store, so a warm launch does not rehash it), `Crypto::material_digest()` and `Converter::identity_key()` (`ConvertLegacyAssets`, format, ABI, bridge SHA-256). With `[Cache] Persistent=1` a matching output is reused; otherwise every startup rebuilds identical bytes. Startup prunes folders of other keys.

Live package generations name the startup folder (`rebuilt_directory`): a matching file is reused even with `Persistent=0` and nothing is pruned or replaced, so an archive the game has mounted is never rewritten.

## Serving

- `BuildResult::rebuilt` maps the archive path to the rebuilt file. The record's `disk_path` is replaced before package composition, so edits inside the archive compose against the rebuilt bytes.
- On Enhanced every lookup of a whole redirect (opens and attribute queries; the size keys the tables) waits for the worker, like loose DLC packs, then gets the rebuilt file (`SL501` once per archive), the mod's file (nothing to rebuild) or nothing. DLC registration is unchanged.
- A rebuild failure (unreadable or damaged level, unconvertible member, missing NG material, I/O) logs `WARN SL590` and withholds that archive alone (`BuildResult::withheld`/`rebuild_failures`): it is never served, its `dlc.rpf` is left out of `dlclist.xml`, edits inside a withheld archive the game does not have are dropped, and the stock file (if any) is served instead. It is never a package-composition failure.
- `PackageReader` reads what the game was served. Legacy never inspects or rebuilds anything.
- A file that is not RPF7 at all is not a rebuild candidate (it is served, or rejected by composition).
- `BuildCacheOptions::rebuild_wanted` can decline single archives (served as they are), so an in-game OPEN reader could take over with the rebuild as the per-archive fallback. `[Loader] RebuildOpenArchives=0` declines all of them (and the hooks then do not wait for the worker on whole redirects); the OPEN-fixture composition tests (`package_archive`, `package_runtime`) use it.

## Live toggles and SandLoaderCheck

A whole `.rpf` is not a live-switchable file (`native_package_runtime`: "Restart required: `<path>`"), so such packages stay restart-only; no live change-set or interior path covers packed packs.

SandLoaderCheck lists the archives it would rebuild or withhold (`rebuilt_archives` in `--json`: archive, source, mod, status, reason, nested_archives), and `--deep` rebuilds them in its temporary folder (`deep.rebuilt`, `deep.rebuild_failures`).

## Not tested in game

- Whether an OPEN archive storing NG-encrypted data with encryption word 1 exists (OpenIV writes plaintext with word 0; such an archive would be served scrambled).
- First-launch timing on the game thread: lookups wait up to 200 s for the worker. Conversions of a large Legacy pack can take longer; the archive is then withheld for that launch and ready on the next one.
