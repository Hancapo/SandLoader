#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Loader-wide SandLoader.ini settings. To add a key: add a field with its default to Settings, a row to
// bool_keys (or a dedicated parse in load), the key to config/SandLoader.ini (it is also the default file),
// and it appears in describe() and the SL001 startup line automatically for bool_keys rows.
namespace sandloader::settings {
enum class LogLevel { info, debug };
struct Settings {
    bool loading_screen_progress = false;  // [Experimental] LoadingScreenProgress
    bool cache_persistent = true;          // [Cache] Persistent
    bool loose_dlc = true;                 // [Loader] LooseDlc
    bool convert_legacy_assets = true;     // [Loader] ConvertLegacyAssets
    bool rebuild_open_archives = true;     // [Loader] RebuildOpenArchives
    LogLevel log_level = LogLevel::info;   // [Log] Level
};
struct BoolKey {
    const wchar_t* section;
    const wchar_t* key;
    bool Settings::* field;
};
inline constexpr BoolKey bool_keys[]{
    {L"Experimental", L"LoadingScreenProgress", &Settings::loading_screen_progress},
    {L"Cache", L"Persistent", &Settings::cache_persistent},
    {L"Loader", L"LooseDlc", &Settings::loose_dlc},
    {L"Loader", L"ConvertLegacyAssets", &Settings::convert_legacy_assets},
    {L"Loader", L"RebuildOpenArchives", &Settings::rebuild_open_archives},
};
// [Mod:<folder>] key written by earlier versions; ignored (the package's visualsettings.dat follows Enabled). Startup
// logs SL108, SandLoaderCheck reports a note, and saving Enabled from the Mods tab removes it from that section.
inline constexpr const wchar_t* obsolete_mod_key = L"VisualSettingsEnabled";
// 1/0, true/false, yes/no, on/off; ASCII case-insensitive, surrounding blanks ignored. Anything else is nullopt.
std::optional<bool> parse_bool(std::wstring_view text);
std::optional<LogLevel> parse_log_level(std::wstring_view text);
// Raw value of [section] key; nullopt when the key is absent or empty. Throws when the value is too long.
std::optional<std::wstring> read(const std::filesystem::path& ini, const wchar_t* section, const wchar_t* key);
// Whether [section] has key at all, even with an empty value. Never throws.
bool has_key(const std::filesystem::path& ini, const wchar_t* section, const wchar_t* key) noexcept;
// One bool_keys switch read on its own (for components that only receive the INI path); never throws. An absent,
// invalid or unreadable value keeps the default (reported as SL090 by load at startup).
bool read_bool(const std::filesystem::path& ini, bool Settings::* field) noexcept;
struct Loaded {
    Settings values;
    bool created = false;               // the default INI was written because none existed
    std::vector<std::string> warnings;  // invalid values (defaults used) or an INI that could not be created
};
// Creates the default INI when the file is missing, then reads every key. Never throws.
Loaded load(const std::filesystem::path& ini) noexcept;
// "LoadingScreenProgress=1 Persistent=1 LooseDlc=1 ConvertLegacyAssets=1 RebuildOpenArchives=1 Log=info", in key order.
std::string describe(const Settings& settings);
// Content of config/SandLoader.ini, embedded at build time.
std::string_view default_ini() noexcept;
}  // namespace sandloader::settings
