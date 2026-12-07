#include "game/native_package_runtime.cpp"
#include "fixtures.hpp"
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
int main() {
    try {
        unsigned applies = 0, saves = 0, rollbacks = 0, finishes = 0;
        bool ready = false, save_fails = false, restore_ready = false, finish_fails = false;
        auto operation = [&] {
            return sandloader::PackageOperation{[&] {
                                                    ++applies;
                                                    return ready;
                                                },
                                                [&] {
                                                    ++saves;
                                                    if (save_fails) throw std::runtime_error("save failed");
                                                },
                                                [&] {
                                                    ++rollbacks;
                                                    return restore_ready;
                                                },
                                                [&] {
                                                    ++finishes;
                                                    if (finish_fails) throw std::runtime_error("resume failed");
                                                }};
        };
        auto success = operation();
        success.step();
        CHECK(!saves && !success.finished);
        ready = true;
        finish_fails = true;
        bool threw = false;
        try {
            success.step();
        } catch (const std::runtime_error&) { threw = true; }
        CHECK(threw);
        CHECK(saves == 1 && success.accepted && !success.reverting);
        finish_fails = false;
        success.step();
        success.step();
        CHECK(success.finished && saves == 1 && finishes == 2 && !rollbacks);
        save_fails = true;
        auto failure = operation();
        failure.step();
        CHECK(failure.reverting && !failure.accepted && failure.error == "save failed");
        failure.step();
        CHECK(!failure.finished && rollbacks == 1);
        restore_ready = true;
        failure.step();
        failure.step();
        CHECK(failure.finished && saves == 2 && rollbacks == 2 && finishes == 3);
        auto apply_failure = operation();
        apply_failure.apply = []() -> bool { throw std::runtime_error("apply failed"); };
        apply_failure.step();
        CHECK(apply_failure.reverting && saves == 2);
        apply_failure.rollback = []() -> bool { throw std::runtime_error("restore failed"); };
        threw = false;
        try {
            apply_failure.step();
        } catch (const std::runtime_error&) { threw = true; }
        CHECK(threw);
        CHECK(!apply_failure.accepted && !apply_failure.finished);
        apply_failure.rollback = [] { return true; };
        apply_failure.step();
        CHECK(apply_failure.finished && saves == 2);

        // Live-capable packages keep their behaviour; other unavailable reasons stay unavailable.
        auto live = sandloader::present(true, true, "", true, true);
        CHECK(live.enabled && live.available && !live.restart && live.detail == "Enabled. Select to disable this mod.");
        CHECK(!sandloader::present(true, true, "", true, false).available);
        auto waiting = sandloader::present(false, false, "Restart required: a.rpf", false, true);
        CHECK(!waiting.available && !waiting.restart && waiting.detail == "Waiting for native settings");
        for (std::string_view reason :
             {"Package scanning did not complete", "No supported game files in this package"}) {
            auto item = sandloader::present(true, false, reason, true, true);
            CHECK(item.enabled && !item.available && !item.restart && item.detail == reason);
        }
        // Restart-only packages: selectable, showing the saved choice and a marker while it differs from the game.
        const std::string reason = "Restart required: unpacked DLC pack mypack";
        auto ini = sandloader::fs::temp_directory_path() /
                   ("sandloader-restart-" + std::to_string(GetCurrentProcessId())) / "SandLoader.ini";
        std::string text = "[Mod:Big]\r\nPriority=5\r\nVisualSettingsEnabled=0\r\n";
        write_file(ini, sandloader::Bytes(text.begin(), text.end()));
        sandloader::ModPackage mod;
        mod.id = "Big";
        mod.root = ini.parent_path() / "SandLoader/mods" / "Big";
        mod.enabled = true;
        std::vector<std::string> lines;
        sandloader::Trace trace([&](std::string_view line) { lines.emplace_back(line); });
        bool saved = mod.enabled;
        auto toggle = [&] {  // Impl::save_for_next_launch with the runtime's bookkeeping.
            auto error = sandloader::save_for_restart(ini, mod, !saved, mod.enabled, trace);
            if (error.empty()) saved = !saved;
            return error;
        };
        auto item = sandloader::present(mod.enabled, saved, reason, true, true);
        CHECK(item.enabled && item.available && !item.restart);
        CHECK(item.detail.find("Takes effect after restarting the game") != std::string::npos &&
              item.detail.ends_with(reason));
        CHECK(toggle().empty() && !saved);
        CHECK(GetPrivateProfileIntW(L"Mod:Big", L"Enabled", 9, ini.c_str()) == 0 &&
              GetPrivateProfileIntW(L"Mod:Big", L"Priority", 0, ini.c_str()) == 5);
        wchar_t stale[8]{};
        CHECK(!GetPrivateProfileStringW(L"Mod:Big", L"VisualSettingsEnabled", L"", stale, 8, ini.c_str()));
        CHECK(lines.back() == "SL109 MOD Big Enabled=0 saved; applies after restart");
        item = sandloader::present(mod.enabled, saved, reason, true, true);
        CHECK(!item.enabled && item.available && item.restart && !item.pending);
        CHECK(item.detail.starts_with("Disabled for the next launch. Takes effect after restarting the game") &&
              item.detail.ends_with(reason));
        CHECK(
            !sandloader::present(mod.enabled, saved, reason, true, false).available);  // A live transaction is running.
        // Selecting again restores the running state and clears the marker.
        CHECK(toggle().empty() && saved && GetPrivateProfileIntW(L"Mod:Big", L"Enabled", 9, ini.c_str()) == 1);
        CHECK(lines.back() == "SL109 MOD Big Enabled=1 saved; matches the running game");
        item = sandloader::present(mod.enabled, saved, reason, true, true);
        CHECK(item.enabled && item.available && !item.restart);
        // An unwritable INI keeps the previous choice and reports the error.
        auto lock = CreateFileW(ini.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(lock != INVALID_HANDLE_VALUE);
        auto error = toggle();
        CloseHandle(lock);
        CHECK(error.starts_with("Could not save SandLoader.ini: ") && saved);
        CHECK(GetPrivateProfileIntW(L"Mod:Big", L"Enabled", 9, ini.c_str()) == 1);
        CHECK(lines.back().starts_with("WARN SL198 MOD Big Enabled=0 could not be saved; previous choice kept: "));
        CHECK(!sandloader::present(mod.enabled, saved, reason, true, true).restart);
        std::error_code ec;
        sandloader::fs::remove_all(ini.parent_path(), ec);

        // Live map capability: covered visual files and live-capable maps switch live; any other
        // file, a refused map or unavailable live maps keep the exact restart reason.
        {
            sandloader::Discovery state;
            sandloader::ModPackage map_mod;
            map_mod.id = "Map";
            map_mod.scan_complete = true;
            state.packages.push_back(map_mod);
            auto add = [&](std::string path) {
                auto file = sandloader::classify("C:/mods/Map/" + path, path);
                file.mod_id = "Map";
                state.candidates.push_back(file);
            };
            add("x64i.rpf/levels/gta5/area.rpf/area_hd.ymap");
            add("x64i.rpf/levels/gta5/area.rpf/area_props.ytd");
            sandloader::BuildResult empty_build;
            sandloader::Crypto no_keys;
            sandloader::PackageReader reader("C:/no-game", state, empty_build, no_keys);
            sandloader::NativePackageFiles nothing(reader, reader, [](std::span<const std::string> paths) {
                return std::vector<std::vector<std::string>>(paths.size());
            });
            std::vector<std::string> asked;
            auto live = [&](const sandloader::Override& file) {
                asked.push_back(file.relative_path);
                return std::string();
            };
            CHECK(sandloader::unsupported(state, 0, nothing, live).empty() && asked.size() == 2);
            CHECK(sandloader::map_files(state, 0, nothing).size() == 2 &&
                  !sandloader::has_visual_files(state, 0, nothing));
            auto refused = [](const sandloader::Override& file) {
                return file.relative_path.ends_with(".ymap") ? std::string("map parent changes") : std::string();
            };
            CHECK(sandloader::unsupported(state, 0, nothing, refused) ==
                  "Restart required: x64i.rpf/levels/gta5/area.rpf/area_hd.ymap: map parent changes");
            // Guard mismatch (SL490): the runtime's refusal names the unavailable live maps.
            auto off = [](const sandloader::Override&) {
                return std::string("live map switching is unavailable (SL490: function RVA 934650 differs)");
            };
            CHECK(
                sandloader::unsupported(state, 0, nothing, off)
                    .ends_with("area_hd.ymap: live map switching is unavailable (SL490: function RVA 934650 differs)"));
            CHECK(sandloader::unsupported(state, 0, nothing) ==
                  "Restart required: x64i.rpf/levels/gta5/area.rpf/area_hd.ymap");
            CHECK(!sandloader::NativeMapData::unsupported(nullptr).empty());
            std::vector<std::uint8_t> not_the_game(4096);
            CHECK(!sandloader::NativeMapData::unsupported(not_the_game.data()).empty());
            // Streamed YTYPs reach the map check (the transaction compares their archetypes); since phase 7 collisions do
            // too (the capability reads the collision against its slot), hi@ variants included.
            asked.clear();
            add("x64i.rpf/levels/gta5/area.rpf/area.ytyp");
            CHECK(sandloader::unsupported(state, 0, nothing, live).empty() && asked.back().ends_with("area.ytyp"));
            state.candidates.pop_back();
            add("x64i.rpf/levels/gta5/area.rpf/hi@area_0.ybn");
            CHECK(sandloader::unsupported(state, 0, nothing, live).empty() && asked.back().ends_with("hi@area_0.ybn"));
            CHECK(sandloader::map_files(state, 0, nothing).size() == 3);
            // Collision guard mismatch (SL438): only the collision edit is restart-only, with the reason.
            auto collision_off = [](const sandloader::Override& file) {
                return file.relative_path.ends_with(".ybn")
                           ? std::string("live collision switching is unavailable (SL438: function RVA 93a810 differs)")
                           : std::string();
            };
            CHECK(sandloader::unsupported(state, 0, nothing, collision_off) ==
                  "Restart required: x64i.rpf/levels/gta5/area.rpf/hi@area_0.ybn: live collision switching is "
                  "unavailable (SL438: function RVA 93a810 differs)");
            CHECK(!sandloader::NativeBounds::unsupported(nullptr).empty() &&
                  !sandloader::NativeBounds::unsupported(not_the_game.data()).empty());
        }
        // Live interior packages: the whole pack switches through the interior transaction, never the map one;
        // without the armed level-init hook (SL493) the row is restart-only; a refused interior names its reason.
        {
            sandloader::Discovery state;
            state.game_root = "C:/no-game";
            sandloader::ModPackage interior;
            interior.id = "Interior";
            interior.scan_complete = true;
            interior.live_interior = true;
            sandloader::ModPackage refused;
            refused.id = "Refused";
            refused.scan_complete = true;
            state.packages = {interior, refused};
            for (auto id : {"Interior", "Refused"}) {
                auto path = "update/x64/dlcpacks/" + sandloader::lower_ascii(id) +
                            "/dlc.rpf/x64/levels/gta5/interiors/a.rpf/a_int.ymap";
                auto file = sandloader::classify("C:/mods/" + std::string(id) + "/" + path, path);
                file.mod_id = id;
                state.candidates.push_back(file);
            }
            sandloader::LiveInteriorPackage refusal;
            refusal.mod_id = "Refused";
            refusal.refusal = "a_int.ymap carries LOD or distant lights";
            state.live_interiors.push_back(refusal);
            sandloader::BuildResult empty_build;
            sandloader::Crypto no_keys;
            sandloader::PackageReader reader("C:/no-game", state, empty_build, no_keys);
            sandloader::NativePackageFiles nothing(reader, reader, [](std::span<const std::string> paths) {
                return std::vector<std::vector<std::string>>(paths.size());
            });
            auto live = [](const sandloader::Override&) { return std::string(); };
            auto reason = sandloader::unsupported(state, 0, nothing, live);
            CHECK(reason.starts_with("Restart required: live interior switching is unavailable (SL493: ") &&
                  sandloader::restart_only(reason));
            CHECK(sandloader::map_files(state, 0, nothing).empty());
            CHECK(sandloader::unsupported(state, 1, nothing, live) ==
                  "Restart required: unpacked DLC pack refused (interior does not switch live: a_int.ymap carries LOD "
                  "or distant lights)");
        }
        // Live DLC map change-set packages: the whole pack switches through the change-set transaction, never the map
        // one; without the armed hooks (SL497) the row is restart-only ("On/Off (restart)"); a refused pack names why.
        {
            sandloader::Discovery state;
            state.game_root = "C:/no-game";
            sandloader::ModPackage maps;
            maps.id = "Goat";
            maps.scan_complete = true;
            maps.live_change_set = true;
            sandloader::ModPackage refused;
            refused.id = "Rival";
            refused.scan_complete = true;
            state.packages = {maps, refused};
            for (auto id : {"Goat", "Rival"}) {
                auto path = "update/x64/dlcpacks/" + sandloader::lower_ascii(id) +
                            "/dlc.rpf/x64/levels/gta5/exterior/update_content.rpf/hei_vb_09_strm_0.ymap";
                auto file = sandloader::classify("C:/mods/" + std::string(id) + "/" + path, path);
                file.mod_id = id;
                state.candidates.push_back(file);
            }
            sandloader::LiveChangeSetPackage refusal;
            refusal.mod_id = "Rival";
            refusal.refusal =
                "hei_vb_09_strm_0.ymap has the same name as a file of Goat (both would overlay the same stock file)";
            state.live_change_sets.push_back(refusal);
            sandloader::BuildResult empty_build;
            sandloader::Crypto no_keys;
            sandloader::PackageReader reader("C:/no-game", state, empty_build, no_keys);
            sandloader::NativePackageFiles nothing(reader, reader, [](std::span<const std::string> paths) {
                return std::vector<std::vector<std::string>>(paths.size());
            });
            auto live = [](const sandloader::Override&) { return std::string(); };
            auto reason = sandloader::unsupported(state, 0, nothing, live);
            CHECK(reason.starts_with("Restart required: live DLC map switching is unavailable (SL497: ") &&
                  sandloader::restart_only(reason));
            CHECK(sandloader::map_files(state, 0, nothing).empty());
            auto row = sandloader::present(true, false, reason, true, true);
            CHECK(row.available && row.restart &&
                  row.enabled == false);  // saved Off for the next launch: "Off (restart)"
            CHECK(sandloader::unsupported(state, 1, nothing, live) ==
                  "Restart required: unpacked DLC pack rival (its map change sets do not switch live: " +
                      refusal.refusal + ")");
        }
        // GTA's visualsettings.dat table could not be validated: only the mod changing that file becomes restart-only
        // (naming why); other captured visual files, live maps and unpacked DLC packs keep their own capability.
        {
            sandloader::Discovery state;
            state.game_root = "C:/no-game";
            for (auto id : {"Visual", "Weather", "Map", "Pack"}) {
                sandloader::ModPackage mod;
                mod.id = id;
                mod.scan_complete = true;
                state.packages.push_back(mod);
            }
            auto add = [&](std::string id, std::string path) {
                auto file = sandloader::classify("C:/mods/" + id + "/" + path, path);
                file.mod_id = id;
                state.candidates.push_back(file);
            };
            const std::string visual = "update/update.rpf/common/data/visualsettings.dat",
                              weather = "update/update.rpf/common/data/weather.xml";
            add("Visual", visual);
            add("Visual", weather);
            add("Weather", weather);
            add("Map", "x64i.rpf/levels/gta5/area.rpf/area_hd.ymap");
            add("Pack", "update/x64/dlcpacks/pack/dlc.rpf/content.xml");
            sandloader::BuildResult empty_build;
            sandloader::Crypto no_keys;
            sandloader::PackageReader reader("C:/no-game", state, empty_build, no_keys);
            sandloader::NativePackageFiles files(reader, reader, [&](std::span<const std::string> paths) {
                std::vector<std::vector<std::string>> result;
                for (const auto& path : paths)
                    result.push_back(path == sandloader::visual_settings_file
                                         ? std::vector<std::string>{"update/update2.rpf/common/data/visualsettings.dat",
                                                                    visual, "common.rpf/data/visualsettings.dat"}
                                         : std::vector<std::string>{weather});
                return result;
            });
            const std::array captured{std::string(sandloader::visual_settings_file),
                                      std::string("commoncrc:/data/weather.xml")};
            files.capture(captured);
            CHECK(files.covers(visual, sandloader::visual_settings_file) &&
                  !files.covers(weather, sandloader::visual_settings_file));
            auto live = [](const sandloader::Override&) { return std::string(); };
            const std::string refused =
                "GTA's startup table (1323 entries) differs from the mounted " + visual + " (1324 entries)";
            for (std::size_t i = 0; i < 3; ++i) CHECK(sandloader::unsupported(state, i, files, live).empty());
            auto reason = sandloader::unsupported(state, 0, files, live, refused);
            CHECK(reason ==
                  "Restart required: " + visual + ": live visualsettings switching is unavailable (" + refused + ")");
            CHECK(sandloader::restart_only(reason));
            auto row = sandloader::present(true, true, reason, true, true);
            CHECK(row.available && !row.restart &&
                  row.detail.ends_with(reason));  // Selectable: saves Enabled for the next launch.
            CHECK(sandloader::unsupported(state, 1, files, live, refused).empty() &&
                  sandloader::unsupported(state, 2, files, live, refused).empty());
            CHECK(sandloader::unsupported(state, 3, files, live, refused) ==
                  "Restart required: unpacked DLC pack pack");
        }
        std::cout
            << "Unvalidated visualsettings table: only mods changing visualsettings.dat are restart-only passed\n";
        std::cout << "Live interior capability (whole pack, SL493 restart-only, refusal reason) passed\n";
        std::cout << "Live DLC map capability (whole pack, SL497 restart-only, refusal reason) passed\n";
        std::cout << "Live map capability classification and SL490 restart-only fallback passed\n";
        std::cout << "Package persistence ordering, delayed rollback and finalization retry passed\n";
        std::cout << "Restart-only Enabled saves, pending-restart state and INI write failure passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
