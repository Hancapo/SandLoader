# Building and testing

## Prerequisites

- Windows x64.
- Visual Studio 2022 C++ Build Tools (MSVC) and a Windows SDK.
- CMake 3.24 or newer. `build.ps1` finds the CMake bundled with Visual Studio when `cmake` is not on `PATH`.
- PowerShell (`pwsh` or Windows PowerShell) for the scripts and the installer tests.
- Optional, for the Legacy asset-conversion bridge: the .NET 10 SDK and a FiveFury.NET checkout (see [Legacy asset conversion](conversion.md)).

## Build script

From PowerShell in the repository root:

```powershell
./build.ps1                          # Release
./build.ps1 -Configuration Debug     # Debug
./build.ps1 -NoConverter             # skip SandLoaderConvert.dll
./build.ps1 -FiveFuryDir <checkout>  # FiveFury.NET location for the bridge
./build.ps1 -Package                 # also stage and zip the release package
```

Output: `build/Release/SandLoader.asi` (or `build/Debug/...`), plus `SandLoaderCheck.exe`, the license texts in `licenses/` and, when built, `SandLoaderConvert.dll`.

The first build downloads zlib 1.3.1, Zopfli 1.0.3, miniz 2.2.0 and MinHook 1.3.4, each pinned by SHA-256; later builds reuse the cached sources. The codecs and the MSVC runtime are linked statically. Package manifests are parsed with the vendored nlohmann/json 3.12.0 (MIT), also compiled into the ASI, so no extra runtime DLL is required. Keep the generated `licenses` directory beside redistributed builds.

Building changes no game files. Windows file properties identify the product as SandLoader.

## CMake presets

With CMake already on `PATH`, the equivalent commands are:

```powershell
cmake --preset windows          # Visual Studio 17 2022, x64, binary dir build/, BUILD_TESTING=ON
cmake --build --preset release
ctest --preset release          # Release configuration, output on failure
```

The conversion bridge is a separate .NET project and is only built by `build.ps1`; CMake and the C++ build never need it.

## NG material

Archives on both game editions use NG-encrypted tables. SandLoader embeds the encoded NG material blob from `src/data/ng-material.bin` so that it decodes the NG tables itself at runtime, using the AES key it finds in the installed game executable.

- CMake cache variable: `SANDLOADER_NG_MATERIAL` (FILEPATH), default `src/data/ng-material.bin`.
- If that file exists, CMake verifies its SHA-256 and compiles it into the core library (and so into the ASI and SandLoaderCheck).
- If it is absent (for example deleted in a fork), the build still succeeds, just without embedded material. Users then supply the NG tables at runtime through the override files in `GAME_ROOT/SandLoader.keys/` (`ng-decrypt.bin`, optionally `ng-encrypt.bin` and `aes.bin`); see [Crypto material](crypto.md).

The blob is committed in `src/data/`. The test suites do not need it; they use synthetic material.

```powershell
cmake --preset windows -DSANDLOADER_NG_MATERIAL=D:/path/to/ng-material.bin   # use a different copy
cmake --preset windows -DSANDLOADER_NG_MATERIAL=none                          # build without it
```

## Installing a build

Install `SandLoader.asi` and `SandLoader.ini` beside the game executable, together with the `SandLoader` folder (see [On-disk layout](layout.md)) and a compatible x64 ASI loader. The release package's `install.ps1` does this for you; see [Release package, installer and checker](packaging.md).

- SandLoader initializes from `DLL_PROCESS_ATTACH` when loaded with `LoadLibrary`. It needs no ScriptHook and no loader-specific exported initialization function. The ASI convention is documented by [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader#writing-plugins).
- The ASI loader must load it before the game opens the archives that need patching. SandLoader cannot retroactively patch handles that are already open or cache data that was already consumed.
- Do not run SandLoader together with another RPF mod loader. Keep the DLL supplied by your ASI loader (for example `dinput8.dll` or `dsound.dll`).
- Runtime logs go to `SandLoader.log` beside the ASI (the previous run is kept as `SandLoader.1.log`); see [Detailed logging](logging.md).
- Optional key overrides are read from `GAME_ROOT/SandLoader.keys`.

## Running the tests

```powershell
ctest --preset release                           # all suites
ctest --preset release -R sandloader_rebuild     # suites matching a regex
ctest --test-dir build -C Debug                  # after a Debug build
```

Assertions stay enabled in Release test builds. Default suites create only synthetic data under `build/` and the user's temporary directory; no game process is started. `sandloader_install` is registered only when `pwsh` or `powershell` is found, and `sandloader_convert_real` is skipped (exit code 77) when the bridge or its fixtures were not built.

See [Testing](testing.md) for what each suite covers and for the optional read-only checks against an installed game.
