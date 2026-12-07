#pragma once
#include <filesystem>
#include <optional>
#include <string>

namespace sandloader {
// Legacy -> Enhanced resource conversion through the optional SandLoaderConvert.dll bridge (convert.hpp).
inline constexpr wchar_t converter_file_name[] = L"SandLoaderConvert.dll";
}  // namespace sandloader
// On-disk layout (docs/layout.md). <base> is the folder of SandLoader.asi and SandLoader.ini; <game> is the folder
// of the game executable. Normally the ASI sits in the game folder and both are the same:
//     <base>/SandLoader.asi, SandLoader.ini, SandLoader.log, SandLoader.1.log
//     <game>/SandLoader/mods/                      mod packages and loose files (game-folder relative)
//     <base>/SandLoader/SandLoaderConvert.dll      optional conversion bridge
//     <base>/SandLoader/cache/                     patch directory (cache.hpp select_patch_directory)
//     <base>/SandLoader/cache/live/<pid>-<tick>/   live package sessions (live_cleanup.hpp)
//     <game>/SandLoader.keys/                      explicit crypto material (unchanged)
namespace sandloader::layout {
inline constexpr wchar_t folder_name[] = L"SandLoader";
inline std::filesystem::path folder(const std::filesystem::path& base) { return base / folder_name; }
inline std::filesystem::path mods(const std::filesystem::path& game) { return folder(game) / L"mods"; }
// <game>/mods, read by releases before the SandLoader folder. No longer read (it is also OpenIV's folder); see stranded_mods.
inline std::filesystem::path old_mods(const std::filesystem::path& game) { return game / L"mods"; }
inline std::filesystem::path cache(const std::filesystem::path& base) { return folder(base) / L"cache"; }
inline std::filesystem::path live(const std::filesystem::path& base) { return cache(base) / L"live"; }
inline std::filesystem::path converter(const std::filesystem::path& base) { return folder(base) / converter_file_name; }
// Old locations that are no longer used (install.ps1 -Purge removes them): <base>/.tmp, <base>/SandLoader.live and
// %LOCALAPPDATA%/looseloader/.tmp.
inline std::filesystem::path old_live(const std::filesystem::path& base) { return base / L"SandLoader.live"; }
// The game folder of a mods folder: <game>/SandLoader/mods -> <game>; any other folder (tests, tools) -> its parent.
std::filesystem::path game_of_mods(const std::filesystem::path& mods);
// old_mods(game) when it holds at least one file while mods(game) holds none (missing or empty): mods probably left
// behind by an update (SL199). Nothing is moved or deleted.
std::optional<std::filesystem::path> stranded_mods(const std::filesystem::path& game);
// The SL199 / SandLoaderCheck text for stranded_mods.
std::string stranded_mods_message(const std::filesystem::path& old);
}  // namespace sandloader::layout
