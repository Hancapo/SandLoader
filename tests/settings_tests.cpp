#include "sandloader/settings.hpp"
#include "core/native_ui.hpp"
#include "fixtures.hpp"
#include <iostream>
#include <random>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace settings = sandloader::settings;
void text_file(const sandloader::fs::path& path, std::string_view text) {
    write_file(path, sandloader::Bytes(text.begin(), text.end()));
}
bool any(const std::vector<std::string>& lines, std::string_view needle) {
    for (const auto& line : lines)
        if (line.find(needle) != std::string::npos) return true;
    return false;
}
int main() {
    try {
        for (auto text : {L"1", L"true", L"TRUE", L"Yes", L"on", L"  On\t"}) CHECK(settings::parse_bool(text) == true);
        for (auto text : {L"0", L"false", L"False", L"NO", L"off", L" 0 "}) CHECK(settings::parse_bool(text) == false);
        for (auto text : {L"", L"2", L"-1", L"01", L"enabled", L"truee", L"y", L"1 ; comment", L"o n"})
            CHECK(!settings::parse_bool(text));
        CHECK(settings::parse_log_level(L"Debug") == settings::LogLevel::debug &&
              settings::parse_log_level(L"info") == settings::LogLevel::info);
        CHECK(!settings::parse_log_level(L"verbose") && !settings::parse_log_level(L""));

        auto root =
            sandloader::fs::temp_directory_path() / ("sandloader-settings-" + std::to_string(std::random_device{}()));
        sandloader::fs::create_directories(root);
        // A missing INI is created from config/SandLoader.ini, and its values are then read back.
        auto ini = root / "SandLoader.ini";
        auto first = settings::load(ini);
        CHECK(first.created && first.warnings.empty() && sandloader::fs::exists(ini));
        auto written = sandloader::read_loose(ini);
        CHECK(std::string(written.begin(), written.end()) == settings::default_ini());
        CHECK(settings::default_ini().find("[Log]") != std::string_view::npos);
        CHECK(first.values.loading_screen_progress && first.values.log_level == settings::LogLevel::info);
        CHECK(settings::describe(first.values) ==
              "LoadingScreenProgress=1 Persistent=1 LooseDlc=1 ConvertLegacyAssets=1 RebuildOpenArchives=1 Log=info");
        auto again = settings::load(ini);
        CHECK(!again.created && again.warnings.empty());
        // Accepted spellings, and absent keys keep their defaults.
        text_file(ini, "[Experimental]\nLoadingScreenProgress=Off\n[Log]\nLevel=DEBUG\n");
        auto spelled = settings::load(ini);
        CHECK(!spelled.created && spelled.warnings.empty() && !spelled.values.loading_screen_progress);
        CHECK(spelled.values.log_level == settings::LogLevel::debug &&
              settings::describe(spelled.values) == "LoadingScreenProgress=0 Persistent=1 LooseDlc=1 "
                                                    "ConvertLegacyAssets=1 RebuildOpenArchives=1 Log=debug");
        text_file(ini, "[Other]\nKey=1\n");
        auto empty = settings::load(ini);
        CHECK(empty.warnings.empty() && !empty.values.loading_screen_progress &&
              empty.values.log_level == settings::LogLevel::info);
        // Invalid text warns and keeps the default instead of silently becoming 0.
        text_file(ini, "[Experimental]\nLoadingScreenProgress=maybe\n[Log]\nLevel=verbose\n");
        auto invalid = settings::load(ini);
        CHECK(invalid.warnings.size() == 2 && !invalid.values.loading_screen_progress &&
              invalid.values.log_level == settings::LogLevel::info);
        CHECK(any(invalid.warnings, "SL090 SandLoader.ini [Experimental] LoadingScreenProgress=maybe is invalid"));
        CHECK(any(invalid.warnings,
                  "SL090 SandLoader.ini [Log] Level=verbose is invalid (expected info or debug); using info"));
        text_file(ini, "[Experimental]\nLoadingScreenProgress=" + std::string(300, '1') + "\n");
        auto long_value = settings::load(ini);
        CHECK(long_value.warnings.size() == 1 && any(long_value.warnings, "too long") &&
              !long_value.values.loading_screen_progress);
        // No INI is created where the directory is missing; defaults still apply.
        auto absent = settings::load(root / "missing/SandLoader.ini");
        CHECK(!absent.created && !sandloader::fs::exists(root / "missing"));

        // Per-mod switches share the parser; invalid text disables the package with a diagnostic.
        auto mods = root / "SandLoader/mods";
        text_file(mods / "Alpha/mod.json", "{}");
        write_file(mods / "Alpha/update/update.rpf/common/data/gta5.meta", {'A'});
        text_file(ini, "[Mod:Alpha]\nEnabled=off\n");
        auto found = sandloader::discover(mods, ini);
        CHECK(found.packages.size() == 1 && found.packages[0].valid && !found.packages[0].enabled);
        CHECK(!settings::has_key(ini, L"Mod:Alpha", settings::obsolete_mod_key) &&
              settings::has_key(ini, L"Mod:Alpha", L"Enabled"));
        // The obsolete switch is ignored entirely, even when its value would be invalid.
        text_file(ini, "[Mod:Alpha]\nEnabled=Yes\nVisualSettingsEnabled=maybe\n");
        found = sandloader::discover(mods, ini);
        CHECK(found.packages[0].valid && found.packages[0].enabled && found.diagnostics.empty());
        CHECK(settings::has_key(ini, L"Mod:Alpha", settings::obsolete_mod_key));
        text_file(ini, "[Mod:Alpha]\nVisualSettingsEnabled=\n");
        CHECK(settings::has_key(ini, L"Mod:Alpha", settings::obsolete_mod_key) &&
              !settings::has_key(ini, L"Mod:Beta", L"Enabled"));
        text_file(ini, "[Mod:Alpha]\nEnabled=maybe\n");
        found = sandloader::discover(mods, ini);
        CHECK(!found.packages[0].valid && !found.packages[0].enabled &&
              any(found.diagnostics, "Enabled must be 1/0, true/false, yes/no or on/off"));

        // Trace levels: component sinks see debug lines; a loader-style info sink drops them unformatted.
        std::vector<std::string> lines;
        sandloader::Trace verbose([&](std::string_view line) { lines.emplace_back(line); });
        verbose("SL100 info {}", 1);
        verbose.debug("HOOK installed api={}", "ReadFile");
        CHECK(verbose.debug_enabled() &&
              lines == std::vector<std::string>({"SL100 info 1", "DEBUG HOOK installed api=ReadFile"}));
        lines.clear();
        sandloader::Trace quiet([&](std::string_view line) { lines.emplace_back(line); }, false);
        quiet.debug("hidden {}", 2);
        quiet("WARN SL090 shown");
        CHECK(!quiet.debug_enabled() && lines == std::vector<std::string>({"WARN SL090 shown"}));
        CHECK(!sandloader::Trace().debug_enabled());

        // The executable identity is computed once per path; later calls reuse it even if the file changes.
        auto exe = root / "GTA5_Enhanced.exe";
        sandloader::Bytes body(3 << 20);
        for (std::size_t i = 0; i < body.size(); ++i) body[i] = static_cast<std::uint8_t>(i * 7);
        write_file(exe, body);
        const auto& identity = sandloader::native_ui::executable_identity(exe);
        CHECK(identity.sha256 == sandloader::native_ui::sha256(body) && identity.error.empty() && !identity.supported &&
              identity.version.empty());
        write_file(exe, {'X'});
        CHECK(&sandloader::native_ui::executable_identity(exe) == &identity &&
              identity.sha256 == sandloader::native_ui::sha256(body));
        CHECK(!sandloader::native_ui::supported_image(exe));
        const auto& missing = sandloader::native_ui::executable_identity(root / "absent.exe");
        CHECK(missing.sha256.empty() && missing.error.find("cannot open executable") != std::string::npos);
        sandloader::fs::remove_all(root);
        std::cout << "Settings parsing, default INI, per-mod switches, trace levels and executable identity passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
