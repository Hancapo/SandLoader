# Crypto material

GTA V archives use AES-encrypted tables (older archives) and NG-encrypted tables (most archives on both editions). SandLoader needs:

- the **AES key**, found automatically in the installed game executable;
- the **NG tables** (101 round-key sets, 17 decryption-table sets and a 256-byte filename map), either decoded from material embedded at build time or supplied as override files.

No game keys or tables are distributed with SandLoader, and no plaintext keys, tables or derived inverse caches are written to disk.

## AES key discovery

Automatic discovery scans `GAME_ROOT/GTA5.exe`, then `GTA5_Enhanced.exe`, for 32-byte candidates at eight-byte-aligned offsets. A candidate must match the known SHA-1 fingerprint of the game's AES key, `a0796128a775720ac204d9819f68c172e3952c6d`.

- The scanner uses bounded, overlapping file chunks and never loads or executes either file.
- An unreadable executable candidate is skipped so the next candidate can be scanned.
- Candidate fingerprints use a built-in SHA-1 calculation specialized to 32-byte keys, so discovery does not depend on a Windows SHA-1 provider. AES transforms use Windows CNG.

## NG tables

### Embedded material (build time)

When the build found an NG material file (CMake cache variable `SANDLOADER_NG_MATERIAL`, default `src/data/ng-material.bin`; see [Building](building.md#ng-material)), its SHA-256 is verified and the encoded payload is compiled in. At runtime the discovered AES key decodes it: four subtractive PRNG byte streams, AES ECB on complete blocks, and bounded raw-deflate expansion. The first 306256 decoded bytes provide the 101 round-key sets, the 17 decryption-table sets and the 256-byte filename map; any further decoded bytes are ignored. No external file is needed at runtime in this case.

The material file ships in `src/data/`. Builds without it (`-DSANDLOADER_NG_MATERIAL=none`) work normally; NG tables must then be supplied through the override files below.

### Derived encryption tables

NG encryption tables are derived in memory from the decoded decryption tables. The implementation validates each byte table's affine image and each round's invertibility, then stores inverse coordinates and byte permutations. This compact representation replaces large precomputed lookup-table files. Unusual explicit tables that do not meet that affine structure require a supplied `ng-encrypt.bin` override.

## Override files

Optional files under `GAME_ROOT/SandLoader.keys` override or supply material, using the FiveFury.NET `GameCrypto` byte layout:

| File | Size | Contents |
| --- | --- | --- |
| `aes.bin` | 32 bytes | AES-256 key |
| `ng-decrypt.bin` | 306000 bytes | 101\*17\*16 key bytes, then 17\*16\*256 little-endian uint32 decryption table words |
| `ng-encrypt.bin` | 53755904 bytes | 278528 bytes of inverse table words, then 17\*16 lookup tables of 196608 bytes each (three 65536-byte levels) |

Resolution rules:

- Missing AES material falls back to executable discovery.
- Missing NG decryption material is filled from the embedded payload when the build has one and the AES key matches the game fingerprint. Builds without embedded material need `ng-decrypt.bin`.
- Missing inverse material is derived automatically.
- Explicit AES keys with a different fingerprint remain usable for AES without trying to decode the embedded payload.
- Explicit NG decryption overrides use an ASCII case/slash filename mapping; automatically decoded material uses its embedded filename map.
- Malformed override sizes or noninvertible derived tables produce diagnostics.
- Overrides support standalone AES-only or NG-only material.

If discovery finds no matching AES key and there are no override files, RPF patch construction stops, including for OPEN archives. Whole-file redirects remain active because they are registered before the worker's crypto gate. Features that need only part of the material (for example [rebuilding archives for Enhanced](enhanced-rebuild.md)) skip what they cannot handle.

The `SandLoader.keys` directory is ignored by Git. Synthetic material under build and temporary fixture directories cannot decrypt games.
