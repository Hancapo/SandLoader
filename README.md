# SandLoader

SandLoader is a mod loader for GTA V on PC, built as a native x64 ASI plugin (`SandLoader.asi`) from C++20 source. It loads mods from a `SandLoader/mods` folder and serves the modded files to the game while it runs, patching RPF archives and the Enhanced `rpf.cache` in memory and in its own cache folder. The game's own files are never modified. It targets GTA V Enhanced and also keeps working on GTA V Legacy.

## Features

- **Named mod packages** with a `mod.json` manifest, per-mod enable/priority settings in `SandLoader.ini`, and deterministic conflict resolution.
- **Loose game-relative overrides** inside RPF archives (including nested archives), whole-archive replacements and file additions, with automatic `dlclist.xml`/`gameconfig.xml` generation for DLC packs.
- **Unpacked DLC packs**: DLC packs shipped as folders are packed into NG-encrypted RPF7 archives at startup.
- **Packed archives rebuilt for Enhanced**: OPEN/plain or mis-keyed archives made for Legacy are rebuilt with NG tables so Enhanced can read them.
- **Legacy to Enhanced asset conversion** through the optional `SandLoaderConvert.dll` bridge (FiveFury.NET).
- **Persistent build cache** keyed by content digests, so unchanged mods start fast.
- **SandLoaderCheck**, a command-line checker that runs discovery outside the game and reports problems.
- **Release package and installer** (`install.ps1`) with backups, verification and uninstall.
- Experimental, GTA V Enhanced 1.0.1158.16 only:
  - **Mods tab** in the Story Mode pause menu (experimental).
  - **Live package toggles** for graphics/weather mods (experimental).
  - **Live map, collision, interior and DLC map switching** (experimental).
  - **Loading-screen progress text** (experimental).

## Requirements

- Windows 10/11 x64.
- GTA V Enhanced or GTA V Legacy (PC). Experimental features require Enhanced 1.0.1158.16.
- A compatible x64 ASI loader, for example [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader).
- To build: Visual Studio 2022 C++ Build Tools, a Windows SDK and CMake 3.24+. The optional conversion bridge also needs the .NET 10 SDK and a FiveFury.NET checkout.

## Quick build

From PowerShell in the repository root:

```powershell
./build.ps1                           # Release build: build/Release/SandLoader.asi
./build.ps1 -Configuration Debug      # Debug build
./build.ps1 -NoConverter              # skip the optional SandLoaderConvert.dll bridge
./build.ps1 -Package                  # also stage dist/SandLoader-GTAV/ and zip it
```

See [Building and testing](docs/building.md) for prerequisites, CMake presets, the NG material and running the tests.

## Install

The short version: copy `SandLoader.asi` and `SandLoader.ini` beside the game executable, install an ASI loader, and put mods in `SandLoader/mods/`. The release package includes an installer:

```powershell
./install.ps1 [-GameDir <folder>] [-WhatIf]           # install (backs up replaced files)
./install.ps1 [-GameDir <folder>] -Uninstall [-Purge]  # remove, restoring backups
```

- Developer details: [Release package, installer and checker](docs/packaging.md) and [On-disk layout](docs/layout.md).
- End users: [config/README.txt](config/README.txt), shipped in the release zip as `README.txt`.

Use mods in Story Mode only.

## Repository layout

```
include/sandloader/   public headers of the core library
src/core/             sandloader_core static library: discovery, RPF/crypto, caches, settings, map data
src/game/             native game-side integration compiled into the ASI
src/runtime/          the ASI itself: entry point, Windows hooks, live files, loading UI, Mods tab
src/tools/            SandLoaderCheck
src/data/             encoded NG material embedded into the build (ng-material.bin)
converter/            optional .NET NativeAOT SandLoaderConvert.dll bridge (FiveFury.NET)
tests/                C++ test executables, PowerShell installer tests, .NET fixture generators
config/               default SandLoader.ini, example mod.json, end-user README.txt
cmake/                CMake modules (dependencies, tests)
build.ps1             build (and optionally package) script
install.ps1           installer / uninstaller shipped in the release package
package.ps1           release staging and zip
```

## Documentation

| Document | Contents |
| --- | --- |
| [Building and testing](docs/building.md) | Prerequisites, build script, CMake presets, NG material, CTest |
| [On-disk layout](docs/layout.md) | Where the ASI, INI, mods, cache and logs live |
| [Release package, installer and checker](docs/packaging.md) | `-Package`, `install.ps1`, `SandLoaderCheck`, persistent build cache |
| [Named mod packages](docs/mod-packages.md) | `mod.json`, INI settings, priorities and composition |
| [Loose (unpacked) DLC packs](docs/loose-dlc.md) | Packing DLC packs shipped as folders |
| [Packed archives rebuilt for Enhanced](docs/enhanced-rebuild.md) | Rebuilding OPEN/plain/mis-keyed archives with NG tables |
| [Experimental Enhanced Mods tab](docs/mods-tab.md) | The pause-menu Mods tab |
| [Experimental live package toggles](docs/live-packages.md) | Switching visual packages while the game runs |
| [Experimental live map switching](docs/live-maps.md) | Live replacement of existing YMAPs and their assets |
| [Experimental live collision switching](docs/live-collisions.md) | Live replacement of existing YBNs |
| [Experimental live interior switching](docs/live-interiors.md) | New and edited MLO interiors |
| [Experimental live DLC map switching](docs/live-dlc-maps.md) | DLC map change-set packs |
| [Experimental Enhanced loading-screen progress](docs/loading-progress.md) | Native loading-screen status text |
| [Architecture](docs/architecture.md) | Source map and implemented behaviour |
| [Detailed logging](docs/logging.md) | `SandLoader.log`, levels and log codes |
| [Crypto material](docs/crypto.md) | AES/NG key discovery and overrides |
| [Legacy asset conversion](docs/conversion.md) | The `SandLoaderConvert.dll` bridge |
| [Resource scope and remaining work](docs/limitations.md) | Supported resource types and known limits |
| [Testing](docs/testing.md) | Test suites and optional installed-game checks |

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).

## License

SandLoader is released under the MIT License; see [LICENSE](LICENSE).

Third-party components keep their own licenses; their texts are generated into the `licenses` directory of every build and must accompany redistributed builds:

- [zlib](https://zlib.net/) (zlib License)
- [miniz](https://github.com/richgel999/miniz) (MIT)
- [Zopfli](https://github.com/google/zopfli) (Apache 2.0)
- [MinHook](https://github.com/TsudaKageyu/minhook) (BSD 2-Clause)
- [nlohmann/json](https://github.com/nlohmann/json) (MIT), vendored in `third_party/`
- Optional, only in `SandLoaderConvert.dll`: FiveFury.NET (Unlicense) and CommonFury (MIT)

## Disclaimer

SandLoader is an independent project. It is not affiliated with, endorsed by, or sponsored by Rockstar Games or Take-Two Interactive. Grand Theft Auto and GTA V are trademarks of Take-Two Interactive Software, Inc. This repository ships no game files or game assets; the NG material in `src/data/` is encoded and only usable with the AES key from your own game executable. You need your own legitimately owned copy of the game.
