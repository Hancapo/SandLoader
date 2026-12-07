// SandLoaderCheck's report builder: executable, settings, packages, conflicts, crypto, rebuilt archives, deep build.
#include "check_tool_internal.hpp"
#include <windows.h>
#include "sandloader/live_interiors.hpp"
#include "sandloader/live_change_sets.hpp"
#include "sandloader/cache.hpp"
#include "sandloader/crypto.hpp"
#include "sandloader/file_identity.hpp"
#include "sandloader/layout.hpp"
#include "sandloader/loose_dlc.hpp"
#include "sandloader/rpf.hpp"
#include "sandloader/settings.hpp"
#include <algorithm>
#include <cstring>
#include <format>
#include <optional>
#include <random>
#include <set>

namespace check_tool_detail {
void run(const Options& o, const fs::path& game, const std::string& exe_name, Report& r) {
    auto& d = r.data;
    // Game executable: SandLoader prefers Enhanced, like detect_enhanced.
    auto exe_path = game / exe_name;
    std::string exe_sha;
    try {
        exe_sha = sandloader::file_sha256(exe_path);
    } catch (const std::exception& e) { r.errors.push_back(exe_name + ": " + e.what()); }
    const bool enhanced = sandloader::detect_enhanced(game, exe_name);
    const bool supported = exe_name == "GTA5_Enhanced.exe" && exe_sha == exact_build_sha;
    json exe;
    exe["name"] = exe_name;
    exe["path"] = trace_path(exe_path);
    exe["sha256"] = exe_sha.empty() ? json(nullptr) : json(exe_sha);
    auto version = file_version(exe_path);
    exe["file_version"] = version.empty() ? json(nullptr) : json(version);
    exe["mode"] = enhanced ? "Enhanced" : "Legacy";
    exe["supported_build"] = supported;
    exe["expected"] = {{"name", "GTA5_Enhanced.exe"}, {"version", exact_build_name}, {"sha256", exact_build_sha}};
    d["executable"] = exe;
    if (exe_name == "GTA5_Enhanced.exe" && !supported)
        r.warnings.push_back(std::format("{} is not the supported build {} (sha256 {}, found {}); exact-build features "
                                         "(Mods tab, loading-screen progress) stay disabled",
                                         exe_name, exact_build_name,
                                         exe_sha.empty() ? "unreadable" : exe_sha.substr(0, 12) + "...",
                                         version.empty() ? "no version info" : version));
    else if (exe_name == "GTA5.exe")
        r.notes.push_back("GTA5.exe (Legacy): SandLoader loads, exact-build Enhanced features stay off");
    d["asi_installed"] = regular(game / "SandLoader.asi");
    if (!d["asi_installed"].get<bool>()) r.notes.push_back("SandLoader.asi is not beside the executable");

    std::error_code ec;
    auto ini = o.ini.empty() ? game / "SandLoader.ini" : fs::absolute(o.ini, ec);
    const bool ini_found = regular(ini);
    if (!ini_found)
        (o.ini.empty() ? r.notes : r.warnings)
            .push_back("settings file not found: " + trace_path(ini) + "; defaults apply (Enabled=1, Priority=100)");
    auto mods = sandloader::layout::mods(game);
    const bool mods_found = fs::is_directory(mods, ec);
    d["mods_root"] = trace_path(mods);
    d["mods_root_found"] = mods_found;
    if (!mods_found) r.notes.push_back("mods folder not found: " + trace_path(mods));
    // Same condition and text as the loader's SL199.
    auto stranded = sandloader::layout::stranded_mods(game);
    d["old_mods_root"] = stranded ? json(trace_path(*stranded)) : json(nullptr);
    if (stranded) r.warnings.push_back(sandloader::layout::stranded_mods_message(*stranded));
    auto discovery = sandloader::discover(mods, ini);
    json ini_report = {
        {"path", trace_path(ini)}, {"found", ini_found}, {"problems", json::array()}, {"mod_sections", json::array()}};
    if (ini_found) {
        auto checked = check_ini(ini, discovery, r);
        ini_report["problems"] = checked["problems"];
        ini_report["mod_sections"] = checked["mod_sections"];
    }
    ini_report["persistent_cache"] = sandloader::build_cache_options(ini).enabled;
    d["ini"] = ini_report;

    auto files_of = [&](const std::vector<sandloader::Override>& list, const std::string& id) {
        return static_cast<std::size_t>(
            std::count_if(list.begin(), list.end(), [&](const auto& f) { return f.mod_id == id; }));
    };
    json packages = json::array();
    for (const auto& p : discovery.packages) {
        json m;
        m["folder"] = p.id;
        m["name"] = p.name;
        m["version"] = p.version;
        m["author"] = p.author;
        m["types"] = p.types;
        m["enabled"] = p.enabled;
        m["valid"] = p.valid;
        m["priority"] = p.priority;
        m["scan_complete"] = p.scan_complete;
        m["files"] = files_of(discovery.candidates, p.id);
        m["active_files"] = files_of(discovery.overrides, p.id);
        json problems = json::array();
        for (const auto& line : discovery.diagnostics)
            if (line.starts_with(p.id + ": ")) problems.push_back(line.substr(p.id.size() + 2));
        if (auto interior = sandloader::live_interiors::find(discovery, p.id))
            m["live_interior"] = interior->refusal.empty() ? std::string("switches live") : interior->refusal;
        if (auto maps = sandloader::live_change_sets::find(discovery, p.id))
            m["live_dlc_maps"] = maps->refusal.empty() ? std::string("switches live") : maps->refusal;
        m["problems"] = problems;
        packages.push_back(std::move(m));
        if (!p.valid) continue;
        if (!p.enabled)
            r.notes.push_back(
                p.id + ": disabled in " + trace_path(ini.filename()) +
                (p.live_interior ? " (live interior: still mounted on the supported build, hidden until enabled)"
                 : p.live_change_set
                     ? " (DLC map pack: still mounted on the supported build, its map change sets off until enabled)"
                     : ""));
        if (auto interior = sandloader::live_interiors::find(discovery, p.id); interior && !interior->refusal.empty())
            r.notes.push_back(p.id + ": interior switches only after a restart: " + interior->refusal);
        if (auto maps = sandloader::live_change_sets::find(discovery, p.id); maps && !maps->refusal.empty())
            r.notes.push_back(p.id + ": DLC map change sets switch only after a restart: " + maps->refusal);
        if (files_of(discovery.candidates, p.id) == 0) r.warnings.push_back(p.id + ": package contains no game files");
    }
    d["mods"] = packages;
    d["loose_files"] = files_of(discovery.candidates, "");
    d["discovery_mode"] = discovery.packages.empty() ? (discovery.candidates.empty() ? "empty" : "loose") : "packages";
    if (mods_found && discovery.candidates.empty())
        r.notes.push_back("no packages or loose files under " + trace_path(mods));
    for (const auto& line : discovery.diagnostics) {
        if (line.find(": package disabled: ") != std::string::npos ||
            line.find("scan incomplete") != std::string::npos || line.find("discovery incomplete") != std::string::npos)
            r.errors.push_back(line);
        else
            r.warnings.push_back(line);
    }
    d["diagnostics"] = discovery.diagnostics;
    json conflicts = json::array();
    for (const auto& text : discovery.conflicts) conflicts.push_back(parse_conflict(text));
    d["conflicts"] = conflicts;
    if (!conflicts.empty())
        r.warnings.push_back(std::format(
            "{} file conflict(s) between mods, resolved by priority/folder order; see Conflicts", conflicts.size()));
    json redirects = json::array();
    for (const auto& [suffix, target] : discovery.redirects)
        redirects.push_back({{"path", suffix}, {"source", trace_path(target)}});
    d["overrides"] = discovery.overrides.size();
    d["whole_redirects"] = redirects;
    d["dlc_packs"] = discovery.dlc_packs;
    json loose = json::array();
    bool loose_buildable = false;
    for (const auto& pack : discovery.loose_dlc) {
        std::set<std::string> nested, owners;
        for (const auto& f : pack.files) {
            owners.insert(f.mod_id.empty() ? "Loose files" : f.mod_id);
            for (auto at = f.relative_path.find(".rpf/", pack.archive_path.size()); at != std::string::npos;
                 at = f.relative_path.find(".rpf/", at + 1))
                nested.insert(f.relative_path.substr(0, at + 4));
        }
        loose.push_back({{"pack", pack.pack},
                         {"archive", pack.archive_path},
                         {"files", pack.files.size()},
                         {"nested_archives", nested.size()},
                         {"mods", owners},
                         {"warnings", pack.warnings},
                         {"skipped", pack.skipped.empty() ? json(nullptr) : json(pack.skipped)}});
        for (const auto& warning : pack.warnings) r.warnings.push_back("loose DLC " + pack.pack + ": " + warning);
        if (!pack.skipped.empty()) r.warnings.push_back("loose DLC " + pack.pack + " is not loaded: " + pack.skipped);
        loose_buildable = loose_buildable || pack.skipped.empty();
    }
    d["loose_dlc"] = loose;
    // The bridge belongs in SandLoader/ beside SandLoader.asi, which this check expects beside the executable.
    auto convert_options = sandloader::build_cache_options(ini).convert;
    convert_options.library = sandloader::layout::converter(game);
    d["conversion"] = conversion_report(discovery, enhanced, convert_options, r);
    const bool needs_crypto = !discovery.dlc_packs.empty() || loose_buildable ||
                              std::any_of(discovery.overrides.begin(), discovery.overrides.end(), [](const auto& f) {
                                  return !f.archive_path.empty() && !f.inner_path.empty();
                              });

    // Crypto exactly as the build worker loads it; the trace lines report the material source.
    std::vector<std::string> lines;
    sandloader::Trace trace([&](std::string_view line) { lines.emplace_back(line); });
    std::optional<sandloader::Crypto> crypto;
    std::string crypto_error;
    try {
        crypto = sandloader::Crypto::load(game / "SandLoader.keys", trace);
    } catch (const std::exception& e) { crypto_error = e.what(); }
    bool aes = false, ng = false;
    std::string scanned;
    std::vector<std::string> explicit_files;
    for (auto line : lines) {
        // The material lines are debug lines ("DEBUG CRYPTO ...").
        if (line.starts_with("DEBUG ")) line.erase(0, 6);
        if (line.starts_with("CRYPTO explicit material="))
            explicit_files.push_back(line.substr(25, line.find(' ', 25) - 25));
        else if (line.starts_with("CRYPTO scan executable=") && line.ends_with("result=matched"))
            scanned = line.substr(23, line.find(' ', 23) - 23);
        else if (line.starts_with("CRYPTO initializing ")) {
            aes = line.find("AES=true") != std::string::npos;
            ng = line.find("NG=true") != std::string::npos;
        }
    }
    auto has = [&](const char* name) {
        return std::find(explicit_files.begin(), explicit_files.end(), name) != explicit_files.end();
    };
    const bool ready = crypto.has_value();
    json c;
    c["available"] = ready;
    c["aes"] = ready && aes;
    c["ng"] = ready && ng;
    c["aes_source"] = !ready || !aes ? "none" : has("aes.bin") ? "SandLoader.keys/aes.bin" : scanned;
    c["ng_source"] = !ready || !ng           ? "none"
                     : has("ng-decrypt.bin") ? "SandLoader.keys/ng-decrypt.bin"
                                             : "embedded material (game key)";
    c["error"] = crypto_error.empty() ? json(nullptr) : json(crypto_error);
    d["crypto"] = c;
    if (!ready)
        (needs_crypto ? r.errors : r.notes)
            .push_back("crypto material unavailable: " + crypto_error +
                       "; RPF patching stops (whole-file redirects still apply)");
    else if (!ng) {
        if (loose_buildable)
            r.errors.push_back("only AES material is available; unpacked DLC packs need NG material to be packed");
        // Root archive headers are stored in the clear; only NG-encrypted targets need the NG material.
        std::vector<std::string> ng_archives;
        for (const auto& f : discovery.overrides) {
            if (f.archive_path.empty() || f.inner_path.empty()) continue;
            auto root = sandloader::archive_segments(f.archive_path).front();
            if (std::find(ng_archives.begin(), ng_archives.end(), root) != ng_archives.end() ||
                !regular(game / fs::path(root)))
                continue;
            try {
                sandloader::ArchiveFile file(game / fs::path(root));
                auto header = file.read(0, 16);
                std::uint32_t encryption = 0;
                std::memcpy(&encryption, header.data() + 12, 4);
                if (encryption == sandloader::rpf_ng) ng_archives.push_back(root);
            } catch (const std::exception&) {}
        }
        if (!ng_archives.empty())
            r.warnings.push_back(
                "only AES material is available; NG-encrypted archive(s) cannot be patched: " + ng_archives.front() +
                (ng_archives.size() > 1 ? std::format(" and {} more", ng_archives.size() - 1) : std::string{}));
    }
    if (enhanced && !discovery.packages.empty() && !regular(game / "rpf.cache"))
        r.errors.push_back("rpf.cache missing: Enhanced package composition requires a readable rpf.cache");
    // Whole archives the Enhanced loader rebuilds with NG tables (OPEN/plain, or NG keyed for another name/size), as
    // build_patches checks them: top-level ones always, nested ones only in package mode.
    json rebuilt = json::array();
    const bool rebuilding =
        sandloader::settings::read_bool(ini, &sandloader::settings::Settings::rebuild_open_archives);
    if (enhanced && !rebuilding)
        r.notes.push_back(
            "[Loader] RebuildOpenArchives=0: OPEN archives are served as they are (Enhanced cannot read them)");
    if (enhanced && rebuilding)
        for (const auto& f : discovery.overrides) {
            if (f.archive_path.empty() || !f.inner_path.empty()) continue;
            if (sandloader::archive_segments(f.archive_path).size() > 1 && discovery.packages.empty()) continue;
            const auto leaf = trace_path(fs::path(f.archive_path).filename());
            json a{{"archive", f.archive_path},
                   {"source", trace_path(f.disk_path)},
                   {"mod", f.mod_id.empty() ? json(nullptr) : json(f.mod_id)}};
            try {
                std::string reason;
                std::size_t nested = 0;
                if (ready)
                    reason = sandloader::rebuild_reason(f.disk_path, leaf, *crypto, &nested);
                else {
                    // Without crypto only the root header can be read: OPEN or plain roots would be withheld.
                    sandloader::ArchiveFile file(f.disk_path);
                    auto header = file.size() >= 16 ? file.read(0, 16) : sandloader::Bytes(16);
                    std::uint32_t encryption = 0;
                    std::memcpy(&encryption, header.data() + 12, 4);
                    if (!encryption || encryption == sandloader::rpf_open) {
                        a["status"] = "withheld";
                        a["reason"] = "OPEN tables, and NG material to rebuild them is unavailable";
                        r.errors.push_back(
                            f.archive_path +
                            ": OPEN archive cannot be rebuilt without NG material; it would not be loaded");
                        rebuilt.push_back(std::move(a));
                    }
                    continue;
                }
                if (reason.empty()) continue;
                a["status"] = "rebuilt";
                a["reason"] = reason;
                a["nested_archives"] = nested;
                r.notes.push_back(std::format("{}: {}, rebuilt with NG for Enhanced (the first launch rebuilds it; "
                                              "later launches reuse the cache)",
                                              f.archive_path, reason.starts_with("OPEN") ? "OPEN archive" : reason));
            } catch (const std::exception& e) {
                a["status"] = "withheld";
                a["reason"] = e.what();
                r.errors.push_back(f.archive_path + ": archive cannot be read, so it would not be loaded: " + e.what());
            }
            rebuilt.push_back(std::move(a));
        }
    d["rebuilt_archives"] = rebuilt;

    json deep = json(nullptr);
    if (o.deep) {
        deep = json::object();
        json entries = json::array();
        for (const auto& f : discovery.overrides)
            entries.push_back(resolve_entry(game, discovery, f, ready ? &*crypto : nullptr, r));
        deep["entries"] = entries;
        auto work = fs::temp_directory_path(ec) /
                    std::format("SandLoaderCheck-{}-{}", GetCurrentProcessId(), std::random_device{}());
        deep["work_dir"] = trace_path(work);
        if (ec || !fs::create_directories(work, ec)) {
            r.errors.push_back("deep build skipped: cannot create " + trace_path(work));
            deep["ran"] = false;
        } else if (!ready) {
            deep["ran"] = false;
        } else {
            // Reuse the game's persistent build cache read-only, so a warm cache makes the deep check fast.
            sandloader::BuildCacheOptions cache_options;
            cache_options.read_only = true;
            cache_options.enabled = sandloader::build_cache_options(ini).enabled;
            // The loader's build cache: SandLoader/cache, or the %LOCALAPPDATA% fallback when only that one exists.
            auto candidates = sandloader::patch_directory_candidates(game);
            cache_options.directory = candidates.front() / "buildcache";
            for (const auto& candidate : candidates)
                if (fs::is_directory(candidate / "buildcache", ec)) {
                    cache_options.directory = candidate / "buildcache";
                    break;
                }
            cache_options.convert = convert_options;
            cache_options.rebuild_wanted = sandloader::build_cache_options(ini).rebuild_wanted;
            lines.clear();
            auto result = sandloader::build_patches(game, discovery, work, enhanced, trace, {}, &cache_options);
            deep["ran"] = true;
            json patches = json::array();
            for (const auto& p : result.patches)
                patches.push_back({{"path", p.path},
                                   {"spans", p.spans.size()},
                                   {"original_size", p.original_size},
                                   {"virtual_size", p.virtual_size}});
            deep["patches"] = patches;
            deep["failed_archives"] = result.failed_archives;
            deep["cache_published"] = !result.patched_cache.empty();
            deep["diagnostics"] = result.diagnostics;
            deep["cache_hits"] = result.cache.hits;
            deep["cache_misses"] = result.cache.misses;
            json built = json::array();
            for (const auto& [archive, path] : result.loose_dlc) {
                std::error_code size_error;
                auto bytes = fs::file_size(path, size_error);
                built.push_back({{"archive", archive}, {"bytes", size_error ? json(nullptr) : json(bytes)}});
            }
            deep["loose_dlc"] = built;
            deep["loose_dlc_failures"] = result.loose_dlc_failures;
            json archives = json::array();
            for (const auto& [archive, path] : result.rebuilt) {
                std::error_code size_error;
                auto bytes = fs::file_size(path, size_error);
                archives.push_back({{"archive", archive}, {"bytes", size_error ? json(nullptr) : json(bytes)}});
            }
            deep["rebuilt"] = archives;
            deep["rebuild_failures"] = result.rebuild_failures;
            const auto& converted = result.convert;
            deep["conversion"] = {{"files", converted.candidates}, {"converted", converted.converted},
                                  {"cached", converted.cached},    {"unchanged", converted.unchanged},
                                  {"failed", converted.failed},    {"unavailable", converted.unavailable},
                                  {"bridge", converted.bridge},    {"bridge_ms", converted.bridge_us / 1000},
                                  {"failures", converted.failures}};
            // Failed archive entries also appear as build diagnostics; this names the conversion reason once per file.
            for (const auto& line : converted.failures) r.warnings.push_back("conversion failed: " + line);
            for (const auto& line : result.diagnostics) r.errors.push_back("patch build: " + line);
            for (const auto& line : result.loose_dlc_failures)
                r.errors.push_back("unpacked DLC build (the pack would be skipped): " + line);
            for (const auto& line : result.rebuild_failures)
                r.errors.push_back("archive rebuild (the archive would not be loaded): " + line);
            if (!result.failed_archives.empty())
                r.errors.push_back(
                    std::format("patch build rejected {} archive(s); package patches would not be published",
                                result.failed_archives.size()));
            fs::remove_all(work, ec);
            if (fs::exists(work, ec))
                r.warnings.push_back("temporary work directory could not be removed: " + trace_path(work));
        }
    }
    d["deep"] = deep;
}
}  // namespace check_tool_detail
