# SandLoader

A mod loader for GTA V on PC (Enhanced and Legacy), built as a native x64 ASI plugin. Mods go in `SandLoader/mods`;
SandLoader serves the modded files to the game at runtime without ever modifying the game's own files.

## Features

- Mod packages with a `mod.json` manifest, per-mod enable/priority settings and deterministic conflict resolution
- File overrides inside RPF archives (including nested ones), whole-archive replacements and additions
- Unpacked DLC packs, and Legacy archives rebuilt so Enhanced can read them
- Optional Legacy → Enhanced asset conversion (`SandLoaderConvert.dll`)
- Persistent build cache, a command-line checker (`SandLoaderCheck`) and an installer
- Experimental (Enhanced 1.0.1158.16): pause-menu Mods tab, live mod toggles, live map/collision/interior switching

## Install

1. Install an x64 ASI loader, e.g. [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader).
2. Run `install.ps1` from the release zip, or copy `SandLoader.asi` and `SandLoader.ini` beside the game executable.
3. Put mods in `SandLoader/mods/`.

Use mods in Story Mode only. See [config/README.txt](config/README.txt) for the full user guide.

## Build

Requires Visual Studio 2022 (C++ workload) and CMake 3.24+.

```powershell
./build.ps1                 # Release build + tests → build/Release/SandLoader.asi
./build.ps1 -Package        # also create the release zip in dist/
```

See [docs/building.md](docs/building.md) for options, and [docs/](docs/) for everything else (architecture, mod
packages, live switching, logging). Contributions: [CONTRIBUTING.md](CONTRIBUTING.md).

## License

MIT, see [LICENSE](LICENSE). Bundled third-party code (zlib, miniz, Zopfli, MinHook, nlohmann/json, optionally
FiveFury.NET) keeps its own license; the texts ship in the `licenses` folder of every build.

Not affiliated with Rockstar Games or Take-Two Interactive. No game files or assets are included; you need your own
copy of GTA V.
