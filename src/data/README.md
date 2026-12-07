# src/data

## ng-material.bin

The encoded NG material payload that CMake embeds into the core library (and so into the ASI and SandLoaderCheck).

- CMake cache variable `SANDLOADER_NG_MATERIAL` (FILEPATH) points at it; the default is `src/data/ng-material.bin`.
  CMake verifies its SHA-256 before embedding it.
- At runtime SandLoader decodes the NG tables from it using the AES key it finds in the installed game executable.
  The blob is useless without that key.
- Pass `-DSANDLOADER_NG_MATERIAL=none` to build without it. NG tables can then be supplied at runtime through
  `GAME_ROOT/SandLoader.keys/ng-decrypt.bin` (optionally `ng-encrypt.bin` and `aes.bin`).

It is encoded data, not executable code and not a plaintext key. See [docs/crypto.md](../../docs/crypto.md) and
[docs/building.md](../../docs/building.md).
