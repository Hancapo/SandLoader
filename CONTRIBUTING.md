# Contributing

## Building and testing

```powershell
./build.ps1                         # Release build + full test suite
./build.ps1 -Configuration Debug
./build.ps1 -NoConverter            # skip the optional .NET conversion bridge
```

Requires Visual Studio 2022 (C++ workload, Windows SDK) and CMake 3.24+. See [docs/building.md](docs/building.md).
Every change must keep `ctest --test-dir build -C Release` green.

## Code layout

| Folder | Contents |
| --- | --- |
| `include/sandloader/` | Public headers of the core library |
| `src/core/` | `sandloader_core`: discovery, RPF/crypto, caches, settings, map data. No game hooks. |
| `src/game/` | `sandloader_game`: native game-side integration (hooks, streaming, live switching) |
| `src/runtime/` | `sandloader_runtime` + `SandLoader.asi`: start-up, file redirection, in-game UI |
| `src/tools/` | `SandLoaderCheck.exe` |
| `tests/` | One executable per area; see [docs/testing.md](docs/testing.md) |

Internal headers are included relative to `src/` (`#include "core/native_ui.hpp"`); headers in the same folder are
included by file name.

## Style

- C++20, MSVC `/W4 /permissive-`. No new warnings.
- Format with the repository `.clang-format` (clang-format 19, shipped with Visual Studio):
  `clang-format -i <files>`. CI checks formatting.
- Game addresses are only valid for the exact supported executable build; every hooked or called game function is
  guarded by a whole-body SHA-256 check before use. Keep that pattern for new hooks.

## Not accepted

- Game files, game assets or other third-party binaries.
