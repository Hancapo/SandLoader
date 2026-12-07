// build_patches: turns discovery into archive patches, generated XML, loose DLC packs and rebuilt archives.
#include "rpf_internal.hpp"
#include "sandloader/build_cache.hpp"
#include "sandloader/cache.hpp"
#include "sandloader/convert.hpp"
#include "sandloader/crypto.hpp"
#include "sandloader/live_change_sets.hpp"
#include "sandloader/live_interiors.hpp"
#include "sandloader/loose_dlc.hpp"
#include "sandloader/raw_io.hpp"
#include <algorithm>
#include <chrono>
#include <set>
#include <unordered_map>

namespace sandloader {
using namespace rpf_detail;

BuildResult build_patches(const fs::path& game_root, const Discovery& discovery, const fs::path& module_root,
                          std::optional<bool> mode, const Trace& trace, const Trace& progress,
                          const BuildCacheOptions* cache_options) {
    RawFileScope raw_io;
    BuildResult result;
    const bool package_mode = !discovery.packages.empty();
    auto reject_packages = [&] {
        if (!package_mode) return;
        result.patches.clear();
        result.patched_cache.clear();
        for (const auto& mod : discovery.overrides)
            if (!mod.archive_path.empty()) {
                auto path = archive_segments(mod.archive_path).front();
                if (std::find(result.failed_archives.begin(), result.failed_archives.end(), path) ==
                    result.failed_archives.end())
                    result.failed_archives.push_back(std::move(path));
            }
    };
    Crypto crypto;
    trace("BUILD begin root={} overrides={} dlc_packs={} loose_dlc={}", trace_path(game_root),
          discovery.overrides.size(), discovery.dlc_packs.size(), discovery.loose_dlc.size());
    const bool enhanced = mode ? *mode : detect_enhanced(game_root);
    // Enhanced: a whole archive the game cannot read is never served (docs/enhanced-rebuild.md).
    auto withhold = [&](const Override& mod, const std::string& why) {
        trace("WARN SL590 REBUILT archive={} mod={} withheld: {}; Enhanced would crash reading it, so it is not loaded",
              mod.archive_path, mod.mod_id.empty() ? "Loose files" : mod.mod_id, why);
        result.rebuild_failures.push_back(mod.archive_path + ": " + why);
        result.withheld.push_back(mod.archive_path);
    };
    progress("Discovering crypto material");
    try {
        crypto = Crypto::load(game_root / "SandLoader.keys", trace);
    } catch (const std::exception& e) {
        trace("ERROR BUILD crypto gate: {}", e.what());
        result.diagnostics.push_back(e.what());
        // Without NG material OPEN or plain archives cannot be rebuilt; NG and AES ones are served as before.
        if (enhanced)
            for (const auto& mod : discovery.overrides) {
                if (mod.archive_path.empty() || !mod.inner_path.empty() ||
                    archive_segments(mod.archive_path).size() != 1)
                    continue;
                try {
                    ArchiveFile file(mod.disk_path);
                    if (file.size() < 16) continue;
                    auto header = file.read(0, 16);
                    if (u32(header, 0) == rpf_magic && (!u32(header, 12) || u32(header, 12) == rpf_open))
                        withhold(mod, std::string("OPEN tables cannot be rebuilt: ") + e.what());
                } catch (const std::exception&) { /* Unreadable here: the game cannot read it either. */
                }
            }
        reject_packages();
        return result;
    }
    trace("BUILD mode={}", enhanced ? "Enhanced" : "Legacy");
    Bytes original_cache;
    std::vector<PatchSpan> cache_blocks, cache_entries;
    if (enhanced) {
        try {
            original_cache = read_loose(game_root / "rpf.cache");
            trace.debug("CACHE loaded bytes={}", original_cache.size());
            if (package_mode) validate_cache_header(original_cache);
        } catch (const std::exception& e) {
            trace("WARN CACHE load failed: {}", e.what());
            result.diagnostics.push_back(e.what());
        }
    }
    if (package_mode && !result.diagnostics.empty()) {
        reject_packages();
        return result;
    }
    auto mods = discovery.overrides;
    const auto& output_root = module_root.empty() ? game_root : module_root;
    // Without explicit options the INI beside the module decides ([Cache] Persistent, default on).
    const auto options = cache_options ? *cache_options : build_cache_options(output_root / "SandLoader.ini");
    BuildCache persistent(options, output_root, trace);
    Converter converter(options.convert, persistent, trace);
    struct CacheScope {
        BuildCache* previous = active_build_cache;
        Converter* previous_converter = active_converter;
        CacheScope(BuildCache& cache, Converter& convert) {
            active_build_cache = &cache;
            active_converter = &convert;
        }
        ~CacheScope() {
            active_build_cache = previous;
            active_converter = previous_converter;
        }
    } cache_scope(persistent, converter);
    auto finish_cache = [&] {
        converter.finish(result.convert);
        persistent.finish(result.cache);
    };
    // Loose DLC packs are independent new archives: a pack that cannot be built is skipped (and left out of
    // dlclist.xml) without becoming a package-composition failure.
    std::set<std::string> loose_keep;
    fs::path loose_root = options.loose_dlc_directory;
    for (const auto& pack : discovery.loose_dlc) {
        if (!pack.skipped.empty()) continue;
        // Without the armed interior hook nothing could show a disabled interior again: keep today's rule.
        if (pack.inactive && !pack.live_change_set.empty() && !options.live_change_sets) {
            trace("SL421 LIVE CHANGESET pack={} mod={} not mounted: disabled and live DLC map switching is unavailable",
                  pack.pack, pack.live_change_set);
            continue;
        }
        if (pack.inactive && pack.live_change_set.empty() && !options.live_interiors) {
            trace("SL411 LIVE INTERIOR pack={} mod={} not mounted: disabled and live interior switching is unavailable",
                  pack.pack, pack.live_interior);
            continue;
        }
        progress("Packing DLC: {}", pack.pack);
        auto started = std::chrono::steady_clock::now();
        try {
            if (loose_root.empty()) loose_root = select_patch_directory(output_root) / "loosedlc";
            auto built = build_loose_dlc(pack, loose_root, crypto, enhanced, persistent, trace, &converter,
                                         options.live_interiors && !pack.live_interior.empty());
            loose_keep.insert(trace_path(built.path.parent_path().filename()));
            trace("SL105 LOOSE DLC ready pack={} archive={} files={} nested_archives={} bytes={} reused={} "
                  "elapsed_ms={} path={}",
                  pack.pack, pack.archive_path, pack.files.size(), built.archives, built.bytes, built.reused,
                  std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)
                      .count(),
                  trace_path(built.path));
            result.loose_dlc[pack.archive_path] = std::move(built.path);
        } catch (const std::exception& e) {
            trace("WARN SL195 LOOSE DLC pack={} archive={} skipped: {}", pack.pack, pack.archive_path, e.what());
            result.loose_dlc_failures.push_back(pack.archive_path + ": " + e.what());
        }
    }
    {
        std::error_code ec;
        // Nothing was packed: still prune the archives an earlier run left in <module>/SandLoader/cache/loosedlc.
        auto previous = patch_directory_candidates(output_root).front() / "loosedlc";
        if (loose_root.empty() && fs::is_directory(previous, ec)) loose_root = previous;
        if (!loose_root.empty()) prune_loose_dlc(loose_root, loose_keep, trace);
    }
    // Whole archives a mod supplies are served as they are, except on Enhanced when their tables, or a nested archive's,
    // are OPEN, plain or NG keyed for another name/size: the game debug-breaks reading those (AAADC0), so they are rebuilt
    // with NG tables like unpacked packs. Legacy keeps them untouched. One that cannot be rebuilt is withheld alone.
    std::set<std::string> rebuilt_keep;
    fs::path rebuilt_root = options.rebuilt_directory;
    // Live package generations name the startup's folder: whatever the game opened there is reused, never replaced.
    const bool live_generation = !options.rebuilt_directory.empty();
    if (enhanced)
        for (auto& mod : mods) {
            if (mod.archive_path.empty() || !mod.inner_path.empty()) continue;
            // Nested whole records are only read by package composition (into their parent archive).
            if (archive_segments(mod.archive_path).size() > 1 && !package_mode) continue;
            progress("Checking archive: {}", mod.archive_path);
            auto started = std::chrono::steady_clock::now();
            try {
                if (rebuilt_root.empty()) rebuilt_root = select_patch_directory(output_root) / "rebuilt";
                std::function<bool(std::string_view)> wanted;
                if (options.rebuild_wanted)
                    wanted = [&](std::string_view reason) { return options.rebuild_wanted(mod, reason); };
                auto built = rebuild_archive(mod, rebuilt_root, crypto, persistent, trace, &converter, live_generation,
                                             wanted, options.rebuild_keep_unconverted);
                if (!built) continue;
                rebuilt_keep.insert(trace_path(built->path.parent_path().filename()));
                trace("SL500 REBUILT archive={} mod={} reason={}: rebuilt with NG tables for Enhanced "
                      "nested_archives={} entries={} "
                      "converted={} unconverted={} bytes={} reused={} elapsed_ms={} path={}",
                      mod.archive_path, mod.mod_id.empty() ? "Loose files" : mod.mod_id, built->reason, built->archives,
                      built->entries, built->converted, built->unconverted, built->bytes, built->reused,
                      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)
                          .count(),
                      trace_path(built->path));
                result.rebuilt[mod.archive_path] = built->path;
                mod.disk_path = std::move(built->path);
            } catch (const std::exception& e) { withhold(mod, e.what()); }
        }
    if (!result.withheld.empty())
        std::erase_if(mods, [&](const Override& mod) {
            for (const auto& path : result.withheld) {
                if (mod.archive_path == path && mod.inner_path.empty()) return true;
                // Edits inside a withheld archive the game does not have apply to nothing; inside a withheld nested one they
                // would make package composition look for it (and reject every package archive).
                std::error_code ec;
                if ((mod.archive_path == path || mod.archive_path.starts_with(path + "/")) &&
                    (archive_segments(path).size() > 1 || !fs::exists(game_root / fs::path(path), ec)))
                    return true;
            }
            return false;
        });
    if (!live_generation) {
        std::error_code ec;
        // Nothing was rebuilt: still prune what an earlier run left in <module>/SandLoader/cache/rebuilt.
        auto previous = patch_directory_candidates(output_root).front() / "rebuilt";
        if (rebuilt_root.empty() && fs::is_directory(previous, ec)) rebuilt_root = previous;
        if (!rebuilt_root.empty()) prune_loose_dlc(rebuilt_root, rebuilt_keep, trace, "REBUILT");
    }
    auto dlc_packs = discovery.dlc_packs;
    if (!discovery.loose_dlc.empty() || !result.withheld.empty()) {
        std::set<std::string> registered;
        // A withheld dlc.rpf is left out of dlclist.xml like a loose pack that could not be built.
        for (const auto& mod : mods)
            if (!mod.archive_path.empty() && mod.inner_path.empty())
                if (auto pack = dlc_pack_candidate(mod.archive_path)) registered.insert(std::move(*pack));
        for (const auto& pack : discovery.loose_dlc)
            if (result.loose_dlc.contains(pack.archive_path)) registered.insert(pack.pack);
        std::erase_if(dlc_packs, [&](const auto& pack) { return !registered.contains(pack); });
    }
    if (!dlc_packs.empty()) {
        progress("Preparing DLC registration");
        for (bool is_dlc : {true, false}) {
            if (is_dlc ? discovery.suppress_dlclist : discovery.suppress_gameconfig) {
                trace.debug("XML suppressed file={} reason=explicit_override",
                            is_dlc ? "dlclist.xml" : "gameconfig.xml");
                continue;
            }
            const std::string inner = is_dlc ? "common/data/dlclist.xml" : "common/data/gameconfig.xml";
            try {
                auto directory = select_patch_directory(output_root);
                auto base = game_root / "update/update.rpf";
                if (package_mode)
                    if (auto found = discovery.redirects.find("update/update.rpf"); found != discovery.redirects.end())
                        base = found->second;
                ArchiveFile file(base);
                auto toc = read_toc(file, 0, &crypto);
                auto index = toc.find(inner);
                if (!index) throw std::runtime_error("stock XML not found");
                auto bytes = read_binary(file, toc, *index, 0, &crypto);
                std::string xml(bytes.begin(), bytes.end());
                auto proxies =
                    options.live_interiors ? static_cast<int>(live_interiors::reserved_proxies(discovery)) : 0;
                if (!is_dlc && proxies)
                    trace("SL417 LIVE INTERIOR gameconfig.xml InteriorProxy pool {} by {} for live interior packs",
                          xml.find("<PoolName>InteriorProxy</PoolName>") != std::string::npos
                              ? "raised"
                              : "entry missing; not raised",
                          proxies);
                // A disabled change-set pack creates its interior proxies on its first live switch on.
                auto map_proxies =
                    options.live_change_sets ? static_cast<int>(live_change_sets::reserved_proxies(discovery)) : 0;
                if (!is_dlc && map_proxies)
                    trace("SL421 LIVE CHANGESET gameconfig.xml InteriorProxy pool {} by {} for live DLC map packs",
                          xml.find("<PoolName>InteriorProxy</PoolName>") != std::string::npos
                              ? "raised"
                              : "entry missing; not raised",
                          map_proxies);
                proxies += map_proxies;
                xml = is_dlc ? merge_dlc(std::move(xml), dlc_packs, trace) : patch_gameconfig(std::move(xml), proxies);
                auto path = directory / (is_dlc ? "dlclist.xml" : "gameconfig.xml");
                std::ofstream output(path, std::ios::binary | std::ios::trunc);
                if (!output) throw std::runtime_error("generated XML temporary file open failed");
                output.write(xml.data(), static_cast<std::streamsize>(xml.size()));
                output.close();
                if (package_mode && (!output.good() || fs::file_size(path) != xml.size()))
                    throw std::runtime_error("generated XML temporary file write/verify failed");
                // Outside package mode, opened files are queued without checking post-write state or length.
                auto mod = classify(path, "update/update.rpf/" + inner);
                // Generated records are local to the builder; do not expand the startup watch list.
                mods.push_back(std::move(mod));
                trace.debug("XML staged file={} bytes={} watched_update={}", trace_path(path), xml.size(),
                            std::find(discovery.watched.begin(), discovery.watched.end(), "update/update.rpf") !=
                                discovery.watched.end());
            } catch (const std::exception& e) {
                trace("WARN XML file={}: {}", inner, e.what());
                result.diagnostics.push_back(inner + ": " + e.what());
            }
        }
    }
    // Hash-list order determines the last cache edit when original TOC signatures alias.
    std::unordered_map<std::string, std::vector<const Override*>> groups;
    for (const auto& mod : mods)
        if (!mod.archive_path.empty() && (package_mode || !mod.inner_path.empty()))
            groups[archive_segments(mod.archive_path).front()].push_back(&mod);
    std::size_t current = 0, total = 0;
    for (const auto& [path, group] : groups) total += group.size();
    for (const auto& [path, group] : groups) {
        auto group_end = current + group.size();
        try {
            if (package_mode) {
                progress("Composing package archive: {}", path);
                result.patches.push_back(build_package_archive(game_root, path, group, crypto, enhanced, original_cache,
                                                               cache_blocks, trace));
            } else
                result.patches.push_back(build_archive(game_root, path, group, result.diagnostics, crypto, enhanced,
                                                       original_cache, cache_blocks, cache_entries, trace, progress,
                                                       current, total));
        } catch (const std::exception& e) {
            trace("ERROR ARCHIVE path={}: {}", path, e.what());
            result.diagnostics.push_back(path + ": " + e.what());
        }
        current = group_end;
    }
    if (package_mode && !result.diagnostics.empty()) {
        reject_packages();
        finish_cache();
        return result;
    }
    if (!cache_blocks.empty() || !cache_entries.empty()) {
        progress("Writing patched archive cache");
        trace.debug("CACHE applying expanded_tables={} entry_edits={}", cache_blocks.size(), cache_entries.size());
        try {
            auto cache = original_cache;
            // All grown blocks are applied before any individual entry edits.
            for (const auto* spans : {&cache_blocks, &cache_entries})
                for (const auto& span : *spans) {
                    if (span.offset <= cache.size() && span.bytes.size() <= cache.size() - span.offset)
                        std::copy(span.bytes.begin(), span.bytes.end(), cache.begin() + span.offset);
                }
            restamp_cache(cache);
            result.patched_cache = commit_cache(output_root, cache);
            trace("CACHE committed path={} bytes={}", trace_path(result.patched_cache), cache.size());
        } catch (const std::exception& e) {
            trace("ERROR CACHE publication failed: {}", e.what());
            result.diagnostics.push_back(e.what());
        }
    }
    if (package_mode && !result.diagnostics.empty()) reject_packages();
    progress("Publishing patches");
    trace("BUILD done archives={} diagnostics={} cache_published={}", result.patches.size(), result.diagnostics.size(),
          !result.patched_cache.empty());
    finish_cache();
    return result;
}
}  // namespace sandloader
