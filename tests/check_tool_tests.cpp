#include "fixtures.hpp"
#include "sandloader/layout.hpp"
#include <nlohmann/json.hpp>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(std::string("line ") + std::to_string(__LINE__) + ": " + #x);               \
    } while (false)
namespace fs = sandloader::fs;
using nlohmann::json;

namespace {
fs::path tool;
struct Result {
    int code = -1;
    std::string out;
};
Result run(std::wstring arguments, const fs::path& directory = {}) {
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    HANDLE read = nullptr, write = nullptr;
    if (!CreatePipe(&read, &write, &inherit, 0)) throw std::runtime_error("CreatePipe failed");
    SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW startup{sizeof startup};
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = write;
    startup.hStdError = write;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION process{};
    auto command = L"\"" + tool.wstring() + L"\" " + arguments;
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                        directory.empty() ? nullptr : directory.c_str(), &startup, &process)) {
        CloseHandle(read);
        CloseHandle(write);
        throw std::runtime_error("CreateProcess failed");
    }
    CloseHandle(write);
    Result result;
    char buffer[4096];
    DWORD got = 0;
    while (ReadFile(read, buffer, sizeof buffer, &got, nullptr) && got) result.out.append(buffer, got);
    CloseHandle(read);
    WaitForSingleObject(process.hProcess, 60000);
    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    result.code = static_cast<int>(code);
    CloseHandle(process.hProcess);
    CloseHandle(process.hThread);
    return result;
}
std::wstring quoted(const fs::path& path) { return L"\"" + path.wstring() + L"\""; }
json report(const fs::path& game, const std::wstring& extra, int expected) {
    auto result = run(quoted(game) + L" --json " + extra);
    json data;
    try {
        data = json::parse(result.out);
    } catch (const std::exception&) {
        throw std::runtime_error("not JSON (exit " + std::to_string(result.code) + "): " + result.out);
    }
    if (result.code != expected)
        throw std::runtime_error("exit " + std::to_string(result.code) + " expected " + std::to_string(expected) +
                                 ": " + result.out);
    for (auto key : {"tool", "version", "game_root", "notes", "warnings", "errors", "status", "exit_code"})
        CHECK(data.contains(key));
    CHECK(data["exit_code"] == expected && data["tool"] == "SandLoaderCheck");
    return data;
}
void text_file(const fs::path& path, std::string_view content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
}
void package(const fs::path& game, const std::string& folder, const std::string& file, std::string_view bytes) {
    text_file(game / "SandLoader/mods" / folder / "mod.json",
              R"({"schemaVersion":1,"name":")" + folder + R"( display","version":"1.0"})");
    text_file(game / "SandLoader/mods" / folder / fs::path(file), bytes);
}
// Legacy layout (GTA5.exe, no rpf.cache) so the clean case is warning-free without the real executable.
fs::path legacy_game(const fs::path& root) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    text_file(root / "GTA5.exe", "checker fixture; never executed");
    write_test_crypto(root);
    write_file(root / "outer.rpf",
               fixture({{"a.bin", sandloader::Bytes(100, 'a')}, {"b.bin", sandloader::Bytes(100, 'b')}}));
    package(root, "ModA", "outer.rpf/a.bin", "replacement A");
    text_file(root / "SandLoader.ini", "[Mod:ModA]\nPriority=5\n");
    return root;
}
}  // namespace
int main(int argc, char** argv) {
    try {
        if (argc < 2)
            throw std::runtime_error("usage: check_tool_tests <SandLoaderCheck.exe> [<fake SandLoaderConvert.dll>]");
        tool = argv[1];
        auto base = fs::current_path() / "check-tool-fixtures";
        std::error_code ignored;
        fs::remove_all(base, ignored);
        fs::create_directories(base / "empty");

        CHECK(run(L"--bogus").code == 3);
        CHECK(run(L"--ini").code == 3);
        CHECK(run(L"a b").code == 3);
        auto help = run(L"--help");
        CHECK(help.code == 0 && help.out.find("Exit codes") != std::string::npos);
        auto empty = report(base / "empty", L"", 3);
        CHECK(empty["status"] == "unusable" && !empty["errors"].empty());
        CHECK(report(base / "missing-folder", L"", 3)["status"] == "unusable");

        // Clean: one package, no conflicts.
        auto game = legacy_game(base / "clean");
        auto clean = report(game, L"", 0);
        CHECK(clean["status"] == "ok" && clean["warnings"].empty() && clean["errors"].empty());
        CHECK(clean["executable"]["name"] == "GTA5.exe" && clean["executable"]["mode"] == "Legacy" &&
              clean["executable"]["supported_build"] == false);
        CHECK(clean["executable"]["expected"]["sha256"] ==
              "69da07ff67d05e9ded11289e597e8b8dc5855b0a429c085f37d148dc267cb2c5");
        CHECK(clean["executable"]["sha256"].get<std::string>().size() == 64);
        CHECK(clean["mods"].size() == 1 && clean["mods"][0]["folder"] == "ModA" && clean["mods"][0]["enabled"] == true);
        CHECK(clean["mods"][0]["priority"] == 5 && clean["mods"][0]["name"] == "ModA display" &&
              clean["mods"][0]["active_files"] == 1);
        CHECK(clean["conflicts"].is_array() && clean["conflicts"].empty() && clean["crypto"]["available"] == true);
        CHECK(clean["ini"]["found"] == true && clean["ini"]["problems"].empty() && clean["deep"].is_null());
        auto deep = report(game, L"--deep", 0);
        CHECK(deep["deep"]["ran"] == true && deep["deep"]["entries"].size() == 1 &&
              deep["deep"]["entries"][0]["status"] == "replaces");
        CHECK(deep["deep"]["patches"].size() == 1 && deep["deep"]["patches"][0]["path"] == "outer.rpf" &&
              deep["deep"]["diagnostics"].empty());
        CHECK(!fs::exists(game / "SandLoader" / "cache"));  // Nothing is written inside the game folder.
        auto human = run(quoted(game));
        CHECK(human.code == 0 && human.out.find("Result: ok (exit 0)") != std::string::npos);

        // Conflict: ModB has the higher priority and wins.
        package(game, "ModB", "outer.rpf/a.bin", "replacement B");
        text_file(game / "SandLoader.ini", "[Mod:ModA]\nPriority=5\n[Mod:ModB]\nPriority=10\n");
        auto conflict = report(game, L"", 1);
        CHECK(conflict["status"] == "warnings" && conflict["conflicts"].size() == 1);
        const auto& c = conflict["conflicts"][0];
        CHECK(c["path"] == "outer.rpf/a.bin" && c["winner"] == "ModB" && c["winner_priority"] == 10 &&
              c["loser"] == "ModA" && c["loser_priority"] == 5);
        CHECK(c["reason"] == "priority");
        CHECK(run(quoted(game)).out.find("ModB (priority 10) wins over ModA (priority 5)") != std::string::npos);
        // Equal priority: the alphabetically later folder wins.
        text_file(game / "SandLoader.ini", "[Mod:ModA]\nPriority=7\n[Mod:ModB]\nPriority=7\n");
        auto tie = report(game, L"", 1);
        CHECK(tie["conflicts"][0]["winner"] == "ModB" && tie["conflicts"][0]["reason"] == "alphabetical");

        // INI problems: orphan section, invalid global value, misspelled package key, unknown section (note only).
        text_file(game / "SandLoader.ini",
                  "[Mod:ModA]\nPriorty=5\n[Mod:Ghost]\nEnabled=1\n[Cache]\nPersistent=7\n[Future]\nKey=1\n");
        auto ini = report(game, L"", 1);
        CHECK(ini["ini"]["problems"].size() == 4 && ini["ini"]["mod_sections"].size() == 2);
        std::size_t warnings = 0, notes = 0;
        for (const auto& p : ini["ini"]["problems"]) (p["level"] == "warning" ? warnings : notes)++;
        CHECK(warnings == 3 && notes == 1);
        // --ini selects another settings file.
        text_file(base / "other.ini", "[Mod:ModA]\nEnabled=0\n");
        auto other = report(game, L"--ini " + quoted(base / "other.ini"), 0);
        CHECK(other["ini"]["path"].get<std::string>().ends_with("other.ini"));
        CHECK(other["mods"][0]["folder"] == "ModA" && other["mods"][0]["enabled"] == false &&
              other["conflicts"].empty());
        // The obsolete VisualSettingsEnabled key is a note ("no longer used"), not an unknown-key warning.
        text_file(base / "old.ini", "[Mod:ModA]\nEnabled=0\nVisualSettingsEnabled=1\n");
        auto old = report(game, L"--ini " + quoted(base / "old.ini"), 0);
        CHECK(old["ini"]["problems"].size() == 1 && old["ini"]["problems"][0]["level"] == "note");
        CHECK(old["ini"]["problems"][0]["message"].get<std::string>().find("no longer used") != std::string::npos);
        CHECK(old["mods"][0]["enabled"] == false && !old["mods"][0].contains("visual_settings_enabled"));
        // Invalid package setting disables the package: error.
        text_file(game / "SandLoader.ini", "[Mod:ModA]\nEnabled=2\n");
        auto invalid = report(game, L"", 2);
        CHECK(invalid["status"] == "errors" && invalid["mods"][0]["valid"] == false &&
              !invalid["mods"][0]["problems"].empty());

        // Mods left in the old game-folder mods (no longer read): a warning while SandLoader\mods holds no file.
        game = legacy_game(base / "old-mods");
        text_file(game / "mods/Old/mod.json", "{}");
        text_file(game / "mods/Old/outer.rpf/a.bin", "old");
        auto moved = report(game, L"", 0);
        CHECK(moved["warnings"].empty() && moved["old_mods_root"].is_null() && moved["mods"].size() == 1);
        CHECK(moved["mods_root"] == sandloader::trace_path(game / "SandLoader" / "mods"));
        fs::remove_all(game / "SandLoader/mods");
        text_file(game / "SandLoader.ini", "");
        auto stranded = report(game, L"", 1);
        CHECK(stranded["old_mods_root"] == sandloader::trace_path(game / "mods") && stranded["mods"].empty() &&
              stranded["warnings"].size() == 1);
        CHECK(stranded["warnings"][0] == sandloader::layout::stranded_mods_message(game / "mods"));
        CHECK(stranded["warnings"][0].get<std::string>().find("move them to SandLoader\\mods") != std::string::npos);
        fs::create_directories(game / "SandLoader/mods/Empty");
        CHECK(report(game, L"", 1)["old_mods_root"].is_string());
        // Started inside the game's SandLoader folder without a folder argument: the game folder above is checked.
        auto inside = run(L"--json", game / "SandLoader");
        CHECK(inside.code == 1 && json::parse(inside.out)["game_root"] == sandloader::trace_path(game));

        // Deep: an override into an archive that does not exist cannot resolve.
        game = legacy_game(base / "unresolved");
        package(game, "ModC", "missing.rpf/x.bin", "x");
        report(game, L"", 0);
        auto unresolved = report(game, L"--deep", 2);
        bool found = false;
        for (const auto& e : unresolved["deep"]["entries"])
            if (e["path"] == "missing.rpf/x.bin") found = e["status"] == "unresolved";
        CHECK(found);

        // Unpacked DLC packs: listed with file counts and sanity warnings; --deep packs them in the temporary folder.
        game = legacy_game(base / "loose-dlc");
        for (auto name : {"aes.bin", "ng-decrypt.bin", "ng-encrypt.bin"})
            fs::copy_file(fs::current_path() / "crypto-fixtures/SandLoader.keys" / name,
                          game / "SandLoader.keys" / name, fs::copy_options::overwrite_existing);
        write_file(game / "update/update.rpf", update_fixture("<Paths>\n</Paths>", "<x/>"));
        const std::string pack = "update/x64/dlcpacks/cars/dlc.rpf/";
        package(game, "Cars", pack + "setup2.xml", "<SSetupData><deviceName>dlc_cars</deviceName></SSetupData>");
        text_file(game / "SandLoader/mods/Cars" / fs::path(pack + "content.xml"),
                  "<dataFiles><Item><filename>dlc_cars:/%PLATFORM%/gone.rpf</filename>"
                  "<fileType>RPF_FILE</fileType></Item></dataFiles>");
        text_file(game / "SandLoader/mods/Cars" / fs::path(pack + "x64/vehicles.rpf/car.meta"), "meta");
        auto listed = report(game, L"", 1);
        CHECK(listed["loose_dlc"].size() == 1 && listed["loose_dlc"][0]["pack"] == "cars" &&
              listed["loose_dlc"][0]["files"] == 3);
        CHECK(listed["loose_dlc"][0]["nested_archives"] == 1 && listed["loose_dlc"][0]["mods"][0] == "Cars" &&
              listed["loose_dlc"][0]["skipped"].is_null());
        CHECK(listed["loose_dlc"][0]["warnings"].size() == 1 && listed["dlc_packs"][0] == "cars");
        CHECK(listed["warnings"][0].get<std::string>().find("gone.rpf") != std::string::npos);
        auto packed = report(game, L"--deep", 1);
        CHECK(packed["deep"]["loose_dlc"].size() == 1 && packed["deep"]["loose_dlc_failures"].empty() &&
              packed["deep"]["failed_archives"].empty());
        CHECK(packed["deep"]["loose_dlc"][0]["archive"] == "update/x64/dlcpacks/cars/dlc.rpf" &&
              packed["deep"]["loose_dlc"][0]["bytes"] > 0);
        package(game, "Broken", "update/x64/dlcpacks/broken/dlc.rpf/x64/bad.ydr", "not a resource");
        auto broken = report(game, L"--deep", 2);
        CHECK(broken["deep"]["loose_dlc"].size() == 1 && broken["deep"]["loose_dlc_failures"].size() == 1 &&
              broken["deep"]["failed_archives"].empty());
        CHECK(run(quoted(game)).out.find("Unpacked DLC packs (2):") != std::string::npos);
        CHECK(!fs::exists(game / "SandLoader" / "cache"));

        // Legacy -> Enhanced conversion: counted per extension, bridge presence reported, --deep converts through the
        // (fake) bridge beside SandLoader.asi and reports the failure, still writing nothing inside the game folder.
        if (argc >= 3) {
            auto convert = base / "convert";
            fs::create_directories(convert);
            text_file(convert / "GTA5_Enhanced.exe", "not the real executable");
            write_test_crypto(convert);
            auto rsc7 = [](std::uint32_t version, std::string_view body) {
                sandloader::Bytes bytes(16, 0);
                const std::uint32_t header[4]{0x37435352, version, 0x10000000, 0x10000000};
                std::memcpy(bytes.data(), header, 16);
                bytes.insert(bytes.end(), body.begin(), body.end());
                return bytes;
            };
            auto disk = fixture(
                {{"body.ydr", rsc7(159, "stock")}, {"car.ytd", rsc7(5, "stock")}, {"col.ybn", rsc7(43, "stock")}});
            write_file(convert / "outer.rpf", disk);
            {
                sandloader::ArchiveFile file(convert / "outer.rpf");
                auto toc = sandloader::read_toc(file, 0);
                for (std::size_t i = 1; i < toc.entries.size(); ++i) {
                    auto& entry = toc.entries[i];
                    entry.kind = sandloader::EntryKind::resource;
                    entry.stored = 21;
                    entry.size = 0;
                    entry.system_flags = entry.graphics_flags = 0x10000000;
                }
                auto header = sandloader::encode_toc(toc);
                std::copy(header.begin(), header.end(), disk.begin());
            }
            write_file(convert / "outer.rpf", disk);
            sandloader::Bytes cache(8192);
            cache[0] = 'H';
            cache[1] = 'S';
            cache[2] = 'H';
            cache[3] = 'R';
            cache[16] = 1;
            std::copy_n(disk.begin(), 512, cache.begin() + 64);
            write_file(convert / "rpf.cache", cache);
            write_file(convert / "SandLoader/mods/outer.rpf/car.ytd", rsc7(13, "legacy car"));
            write_file(convert / "SandLoader/mods/outer.rpf/body.ydr", rsc7(165, "FAIL legacy body"));
            // A collision shares its version with Enhanced: checked (and converted) by the bridge, used as it is without one.
            write_file(convert / "SandLoader/mods/outer.rpf/col.ybn", rsc7(43, "legacy col"));
            auto missing = report(convert, L"", 1);
            CHECK(missing["conversion"]["candidates"] == 3 && missing["conversion"]["bridge_present"] == false &&
                  missing["conversion"]["by_kind"]["ytd"] == 1);
            CHECK(missing["conversion"]["by_kind"]["ybn"] == 1 &&
                  missing["conversion"]["used_as_is_without_bridge"] == 1);
            bool warned = false, kept = false;
            for (const auto& w : missing["warnings"]) {
                warned =
                    warned || w.get<std::string>().find("2 Legacy resource(s) need conversion (ydr 1, ytd 1) but "
                                                        "SandLoaderConvert.dll is not installed") != std::string::npos;
                kept = kept || w.get<std::string>().find(
                                   "1 collision/map/navmesh/path file(s) (ybn 1) cannot be checked or converted "
                                   "because SandLoaderConvert.dll is not installed") != std::string::npos;
            }
            CHECK(warned && kept);
            // Beside SandLoader.asi, where releases before the SandLoader folder had it, the bridge is not used.
            fs::copy_file(argv[2], convert / "SandLoaderConvert.dll");
            CHECK(report(convert, L"", 1)["conversion"]["bridge_present"] == false);
            fs::copy_file(argv[2], convert / "SandLoader/SandLoaderConvert.dll");
            auto present = report(convert, L"", 1);
            CHECK(present["conversion"]["bridge_present"] == true && present["conversion"]["enabled"] == true);
            CHECK(run(quoted(convert))
                      .out.find("Conversion:     ConvertLegacyAssets=on SandLoaderConvert.dll present; 3 file(s) to "
                                "convert (ybn 1, ydr 1, ytd 1)") != std::string::npos);
            auto converted = report(convert, L"--deep", 2);
            const auto& d = converted["deep"]["conversion"];
            CHECK(d["files"] == 3 && d["converted"] == 2 && d["failed"] == 1 && d["bridge"] == "loaded");
            CHECK(d["failures"].size() == 1 &&
                  d["failures"][0].get<std::string>().find("outer.rpf/body.ydr: fake failure") != std::string::npos);
            CHECK(converted["deep"]["diagnostics"].size() == 1);
            CHECK(!fs::exists(convert / "SandLoader" / "cache"));
            text_file(convert / "SandLoader.ini", "[Loader]\nConvertLegacyAssets=0\n");
            auto off = report(convert, L"", 1);
            CHECK(off["conversion"]["enabled"] == false && off["ini"]["problems"].empty());
            kept = false;
            for (const auto& w : off["warnings"])
                kept = kept || w.get<std::string>().find(
                                   "(ybn 1) cannot be checked or converted because [Loader] ConvertLegacyAssets=0") !=
                                   std::string::npos;
            CHECK(kept);
        }

        // Enhanced: a whole OPEN archive is reported as rebuilt with NG tables; --deep rebuilds it in the temporary folder;
        // one that cannot be read would not be loaded (error).
        {
            auto open = base / "open-archive";
            fs::create_directories(open);
            text_file(open / "GTA5_Enhanced.exe", "not the real executable");
            fs::create_directories(open / "SandLoader.keys");
            for (auto name : {"aes.bin", "ng-decrypt.bin", "ng-encrypt.bin"})
                fs::copy_file(fs::current_path() / "crypto-fixtures/SandLoader.keys" / name,
                              open / "SandLoader.keys" / name, fs::copy_options::overwrite_existing);
            sandloader::Bytes cache(8192);
            cache[0] = 'H';
            cache[1] = 'S';
            cache[2] = 'H';
            cache[3] = 'R';
            cache[16] = 1;
            write_file(open / "rpf.cache", cache);
            write_file(
                open / "SandLoader/mods/x64/custom.rpf",
                tree_fixture({{"a.bin", sandloader::Bytes(64, 'a')}, {"x/inner.rpf", fixture({{"b.bin", {'b'}}})}}));
            auto listed = report(open, L"", 1);
            CHECK(listed["rebuilt_archives"].size() == 1 &&
                  listed["rebuilt_archives"][0]["archive"] == "x64/custom.rpf");
            CHECK(listed["rebuilt_archives"][0]["status"] == "rebuilt" &&
                  listed["rebuilt_archives"][0]["reason"] == "OPEN tables");
            CHECK(listed["rebuilt_archives"][0]["nested_archives"] == 1);
            bool noted = false;
            for (const auto& n : listed["notes"])
                noted = noted || n.get<std::string>().find(
                                     "x64/custom.rpf: OPEN archive, rebuilt with NG for Enhanced") != std::string::npos;
            CHECK(noted);
            CHECK(run(quoted(open))
                      .out.find("Archives rebuilt for Enhanced (1):\n  x64/custom.rpf  rebuilt with NG: OPEN tables") !=
                  std::string::npos);
            auto rebuilt = report(open, L"--deep", 1);
            CHECK(rebuilt["deep"]["rebuilt"].size() == 1 &&
                  rebuilt["deep"]["rebuilt"][0]["archive"] == "x64/custom.rpf" &&
                  rebuilt["deep"]["rebuilt"][0]["bytes"] > 0);
            CHECK(rebuilt["deep"]["rebuild_failures"].empty() && rebuilt["deep"]["diagnostics"].empty());
            CHECK(!fs::exists(open / "SandLoader" / "cache"));
            sandloader::Bytes damaged{'7', 'F', 'P', 'R'};
            damaged.resize(600, 0xEE);
            write_file(open / "SandLoader/mods/x64/broken.rpf", tree_fixture({{"bad.rpf", damaged}}));
            auto broken = report(open, L"--deep", 2);
            CHECK(broken["rebuilt_archives"].size() == 2 && broken["deep"]["rebuild_failures"].size() == 1 &&
                  broken["deep"]["rebuilt"].size() == 1);
            bool withheld = false;
            for (const auto& a : broken["rebuilt_archives"])
                withheld = withheld || (a["archive"] == "x64/broken.rpf" && a["status"] == "withheld");
            CHECK(withheld);
        }

        // Enhanced executable that is not the supported build: warning.
        auto enhanced = base / "enhanced";
        fs::create_directories(enhanced);
        text_file(enhanced / "GTA5_Enhanced.exe", "not the real executable");
        write_test_crypto(enhanced);
        auto unsupported = report(enhanced, L"", 1);
        CHECK(unsupported["executable"]["mode"] == "Enhanced" && unsupported["executable"]["supported_build"] == false);
        CHECK(unsupported["warnings"][0].get<std::string>().find("1.0.1158.16") != std::string::npos);
        std::cout << "SandLoaderCheck exit codes, JSON shape, conflicts, INI problems and deep resolution passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
