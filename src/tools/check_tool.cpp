// SandLoaderCheck: runs SandLoader's startup discovery outside the game and reports the game executable, settings
// problems, packages, file conflicts and crypto material. Nothing is written inside the game folder.
// Usage: SandLoaderCheck.exe [<game folder>] [--ini <path>] [--json] [--deep]
// This file holds the command line, the entry point and the readable/JSON output.
#include "check_tool_internal.hpp"
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <format>
#include <iostream>
#include <optional>
#include <utility>

namespace check_tool_detail {
namespace {
constexpr char usage_text[] =
    "Usage: SandLoaderCheck.exe [<game folder>] [--ini <path>] [--json] [--deep]\n"
    "  <game folder>  directory containing GTA5_Enhanced.exe or GTA5.exe (default: current directory, or the folder "
    "above it\n"
    "                 when that is the game's SandLoader folder)\n"
    "  --ini <path>   SandLoader.ini to check and read [Mod:<folder>] settings from (default: <game "
    "folder>/SandLoader.ini)\n"
    "  --json         print one JSON object on stdout instead of the readable report\n"
    "  --deep         also resolve every overridden archive/entry and compose the patches (converting Legacy "
    "resources) in a\n"
    "                 temporary directory\n"
    "Exit codes: 0 ok, 1 warnings, 2 errors, 3 could not run (bad arguments or no game executable).\n";
enum Exit { exit_ok = 0, exit_warnings = 1, exit_errors = 2, exit_unusable = 3 };

std::optional<Options> parse(int argc, wchar_t** argv, std::string& problem) {
    Options o;
    bool positional = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring_view arg = argv[i];
        if (arg == L"--json")
            o.json = true;
        else if (arg == L"--deep")
            o.deep = true;
        else if (arg == L"--help" || arg == L"-h" || arg == L"/?")
            o.help = true;
        else if (arg == L"--ini") {
            if (++i >= argc) {
                problem = "--ini requires a path";
                return std::nullopt;
            }
            o.ini = argv[i];
        } else if (arg.starts_with(L"-")) {
            problem = "unknown option: " + utf8(arg);
            return std::nullopt;
        } else if (positional) {
            problem = "unexpected argument: " + utf8(arg);
            return std::nullopt;
        } else {
            o.game = arg;
            positional = true;
        }
    }
    return o;
}
std::string describe(const json& c) {
    if (!c.contains("path")) return c["text"].get<std::string>();
    auto reason = c["reason"].get<std::string>();
    std::string why = reason == "priority"       ? "higher priority"
                      : reason == "alphabetical" ? "equal priority, alphabetically later folder"
                                                 : "same owner, later disk path";
    if (!c["whole_archive"].is_null())
        why = "whole archive " + c["whole_archive"].get<std::string>() + " hides it (" + why + ")";
    return std::format("{}: {} (priority {}) wins over {} (priority {}): {}", c["path"].get<std::string>(),
                       c["winner"].get<std::string>(), c["winner_priority"].get<int>(), c["loser"].get<std::string>(),
                       c["loser_priority"].get<int>(), why);
}
void print_human(const Report& r) {
    const auto& d = r.data;
    auto& out = std::cout;
    auto str = [](const json& v) { return v.is_string() ? v.get<std::string>() : std::string("-"); };
    out << "SandLoaderCheck " << SANDLOADER_VERSION << "\n";
    out << "Game folder:    " << str(d["game_root"]) << "\n";
    if (d.contains("executable")) {
        const auto& exe = d["executable"];
        out << std::format(
            "Executable:     {} version={} mode={} supported_build={}\n", str(exe["name"]), str(exe["file_version"]),
            str(exe["mode"]),
            exe["supported_build"].get<bool>()
                ? "yes"
                : std::format("no (expected {} {})", exe["expected"]["name"].get<std::string>(), exact_build_name));
        out << "  sha256:       " << str(exe["sha256"]) << "\n";
    }
    if (d.contains("ini")) {
        out << "SandLoader.asi: " << (d["asi_installed"].get<bool>() ? "installed" : "not found") << "\n";
        out << "Settings:       " << str(d["ini"]["path"]) << (d["ini"]["found"].get<bool>() ? "" : " (not found)")
            << "  persistent cache=" << (d["ini"]["persistent_cache"].get<bool>() ? "on" : "off") << "\n";
        const auto& c = d["crypto"];
        if (c["available"].get<bool>())
            out << std::format("Crypto:         available (AES: {}; NG: {})\n", str(c["aes_source"]),
                               str(c["ng_source"]));
        else
            out << "Crypto:         unavailable: " << str(c["error"]) << "\n";
        out << std::format("Mods folder:    {}{} ({} package(s), {} loose file(s), {} active override(s))\n",
                           str(d["mods_root"]), d["mods_root_found"].get<bool>() ? "" : " (not found)",
                           d["mods"].size(), d["loose_files"].get<std::size_t>(), d["overrides"].get<std::size_t>());
        for (const auto& m : d["mods"]) {
            const bool valid = m["valid"].get<bool>(), enabled = m["enabled"].get<bool>();
            out << std::format("  [{}] {}  name=\"{}\" version={} priority={} files={}{}\n",
                               !valid    ? '!'
                               : enabled ? 'x'
                                         : ' ',
                               str(m["folder"]), str(m["name"]),
                               m["version"].get<std::string>().empty() ? "-" : str(m["version"]),
                               m["priority"].get<int>(), m["files"].get<std::size_t>(),
                               !valid    ? " INVALID"
                               : enabled ? ""
                                         : " disabled");
            for (const auto& problem : m["problems"]) out << "      ! " << str(problem) << "\n";
        }
        if (const auto& conversion = d["conversion"];
            conversion["candidates"].get<std::size_t>() || conversion["bridge_present"].get<bool>()) {
            std::string kinds;
            for (const auto& [kind, count] : conversion["by_kind"].items())
                kinds += std::format("{}{} {}", kinds.empty() ? "" : ", ", kind, count.get<std::size_t>());
            out << std::format("Conversion:     ConvertLegacyAssets={} {} {}; {} file(s) to convert{}\n",
                               conversion["enabled"].get<bool>() ? "on" : "off",
                               trace_path(fs::path(str(conversion["bridge"])).filename()),
                               conversion["bridge_present"].get<bool>() ? "present" : "not installed",
                               conversion["candidates"].get<std::size_t>(), kinds.empty() ? "" : " (" + kinds + ")");
        }
        if (!d["loose_dlc"].empty()) {
            out << std::format("Unpacked DLC packs ({}):\n", d["loose_dlc"].size());
            for (const auto& pack : d["loose_dlc"]) {
                std::string mods;
                for (const auto& owner : pack["mods"]) mods += (mods.empty() ? "" : ", ") + owner.get<std::string>();
                out << std::format("  {}  {} file(s), {} nested archive(s), from {}{}\n", str(pack["archive"]),
                                   pack["files"].get<std::size_t>(), pack["nested_archives"].get<std::size_t>(), mods,
                                   pack["skipped"].is_null() ? "" : " NOT LOADED: " + str(pack["skipped"]));
                for (const auto& warning : pack["warnings"]) out << "      ! " << str(warning) << "\n";
            }
        }
        if (d.contains("rebuilt_archives") && !d["rebuilt_archives"].empty()) {
            out << std::format("Archives rebuilt for Enhanced ({}):\n", d["rebuilt_archives"].size());
            for (const auto& a : d["rebuilt_archives"])
                out << std::format("  {}  {}: {}\n", str(a["archive"]),
                                   a["status"].get<std::string>() == "rebuilt" ? "rebuilt with NG" : "NOT LOADED",
                                   str(a["reason"]));
        }
        if (!d["conflicts"].empty()) {
            out << std::format("Conflicts ({}):\n", d["conflicts"].size());
            for (const auto& conflict : d["conflicts"]) out << "  " << describe(conflict) << "\n";
        }
        const auto& deep = d["deep"];
        if (deep.is_object()) {
            out << std::format("Deep check:     {} override(s) resolved\n", deep["entries"].size());
            for (const auto& e : deep["entries"])
                out << "  " << str(e["path"]) << ": " << str(e["status"])
                    << (e.contains("problem") ? " - " + str(e["problem"]) : "") << "\n";
            if (deep["ran"].get<bool>()) {
                out << std::format("  patch build: {} archive patch(es), {} problem(s), cache hits {} / misses {}\n",
                                   deep["patches"].size(), deep["diagnostics"].size(),
                                   deep["cache_hits"].get<std::size_t>(), deep["cache_misses"].get<std::size_t>());
                if (!deep["loose_dlc"].empty() || !deep["loose_dlc_failures"].empty())
                    out << std::format("  unpacked DLC build: {} packed, {} failed\n", deep["loose_dlc"].size(),
                                       deep["loose_dlc_failures"].size());
                if (!deep["rebuilt"].empty() || !deep["rebuild_failures"].empty())
                    out << std::format("  archive rebuild: {} rebuilt, {} failed\n", deep["rebuilt"].size(),
                                       deep["rebuild_failures"].size());
                if (const auto& conversion = deep["conversion"]; conversion["files"].get<std::size_t>()) {
                    out << std::format(
                        "  conversion: {} converted, {} from cache, {} unchanged, {} failed, {} unavailable (bridge: "
                        "{})\n",
                        conversion["converted"].get<std::size_t>(), conversion["cached"].get<std::size_t>(),
                        conversion["unchanged"].get<std::size_t>(), conversion["failed"].get<std::size_t>(),
                        conversion["unavailable"].get<std::size_t>(), str(conversion["bridge"]));
                    for (const auto& failure : conversion["failures"]) out << "      ! " << str(failure) << "\n";
                }
            } else
                out << "  patch build: skipped\n";
        }
    }
    for (auto [title, list] : {std::pair{"Notes", &r.notes}, {"Warnings", &r.warnings}, {"Errors", &r.errors}})
        if (!list->empty()) {
            out << std::format("{} ({}):\n", title, list->size());
            for (const auto& line : *list) out << "  " << line << "\n";
        }
    out << "Result: " << str(d["status"]) << " (exit " << d["exit_code"].get<int>() << ")\n";
}
int finish(const Options& o, Report& r, int code) {
    r.data["notes"] = r.notes;
    r.data["warnings"] = r.warnings;
    r.data["errors"] = r.errors;
    r.data["exit_code"] = code;
    r.data["status"] = code == exit_ok         ? "ok"
                       : code == exit_warnings ? "warnings"
                       : code == exit_errors   ? "errors"
                                               : "unusable";
    if (o.json)
        std::cout << r.data.dump(2, ' ', false, json::error_handler_t::replace) << '\n';
    else
        print_human(r);
    return code;
}
}  // namespace
}  // namespace check_tool_detail

using namespace check_tool_detail;

int wmain(int argc, wchar_t** argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    struct Console {
        UINT previous = GetConsoleOutputCP();
        Console() { SetConsoleOutputCP(CP_UTF8); }
        ~Console() { SetConsoleOutputCP(previous); }
    } console;
    std::string problem;
    auto options = parse(argc, argv, problem);
    if (!options) {
        std::cerr << problem << "\n" << usage_text;
        return exit_unusable;
    }
    if (options->help) {
        std::cout << usage_text;
        return exit_ok;
    }
    Report r;
    r.data["tool"] = "SandLoaderCheck";
    r.data["version"] = SANDLOADER_VERSION;
    r.data["deep"] = nullptr;
    std::error_code ec;
    auto game = fs::absolute(options->game.empty() ? fs::current_path(ec) : options->game, ec).lexically_normal();
    if (game.filename().empty()) game = game.parent_path();
    auto has_executable = [](const fs::path& folder) {
        return regular(folder / "GTA5_Enhanced.exe") || regular(folder / "GTA5.exe");
    };
    // Started inside <game>/SandLoader (where the package puts this tool) without a folder: check the game folder above.
    if (options->game.empty() && !has_executable(game) &&
        sandloader::lower_ascii(trace_path(game.filename())) == "sandloader" && has_executable(game.parent_path()))
        game = game.parent_path();
    r.data["game_root"] = trace_path(game);
    if (ec || !fs::is_directory(game, ec)) {
        r.errors.push_back("game folder not found: " + trace_path(game));
        return finish(*options, r, exit_unusable);
    }
    std::string exe_name;
    for (auto name : {"GTA5_Enhanced.exe", "GTA5.exe"})
        if (regular(game / name)) {
            exe_name = name;
            break;
        }
    if (exe_name.empty()) {
        r.errors.push_back("neither GTA5_Enhanced.exe nor GTA5.exe is in " + trace_path(game) +
                           "; pass the game folder");
        return finish(*options, r, exit_unusable);
    }
    try {
        run(*options, game, exe_name, r);
    } catch (const std::exception& e) { r.errors.push_back(std::string("check failed: ") + e.what()); }
    return finish(*options, r, !r.errors.empty() ? exit_errors : !r.warnings.empty() ? exit_warnings : exit_ok);
}
