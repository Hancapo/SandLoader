#include "native_package_runtime.hpp"
#include "native_mounts.hpp"
#include "native_archive.hpp"
#include "native_change_sets.hpp"
#include "native_clouds.hpp"
#include "native_interiors.hpp"
#include "native_map_transaction.hpp"
#include "native_settings_batch.hpp"
#include "native_visual_transaction.hpp"
#include "native_work.hpp"
#include "sandloader/build_cache.hpp"
#include "sandloader/cache.hpp"
#include "sandloader/live_cleanup.hpp"
#include "sandloader/live_change_sets.hpp"
#include "sandloader/live_interiors.hpp"
#include "sandloader/loose_dlc.hpp"
#include "sandloader/raw_io.hpp"
#include "sandloader/visual_settings.hpp"
#include <algorithm>
#include <chrono>
#include <future>
#include <mutex>
#include <set>

namespace sandloader {
namespace {
struct PackageOperation {
    std::function<bool()> apply;
    std::function<void()> persist;
    std::function<bool()> rollback;
    std::function<void()> finish;
    bool reverting = false, accepted = false, finished = false;
    std::string error;
    void step() {
        if (finished) return;
        if (!accepted) {
            if (reverting) {
                if (!rollback()) return;
                accepted = true;
            } else
                try {
                    if (!apply()) return;
                    persist();
                    accepted = true;
                } catch (const std::exception& e) {
                    reverting = true;
                    error = e.what();
                    return;
                }
        }
        finish();
        finished = true;
    }
};
struct PackageGeneration {
    Discovery discovery;
    BuildResult build;
    PackageReader reader;
    PackageGeneration(const fs::path& root, Discovery state, BuildResult result, const Crypto& crypto)
        : discovery(std::move(state)), build(std::move(result)), reader(root, discovery, build, crypto) {}
};
constexpr std::string_view visual_settings_file = "commoncrc:/data/visualsettings.dat";
constexpr std::array initial_paths{visual_settings_file,
                                   std::string_view("platform:/levels/gta5/cloudhats/v_clouds.rpf"),
                                   std::string_view("platform:/movies/rockstar_logos.bik")};
void capture_supported(std::uint8_t* image, NativePackageFiles& files) {
    std::vector<std::string> paths(initial_paths.begin(), initial_paths.end());
    files.capture(paths);
    NativeSettingsBatch::capture_baseline(image, files);
}
// Live map check of one file: empty when it switches live, otherwise why not (see live_map_file).
using MapRefusal = std::function<std::string(const Override&)>;
// A new-interior package (live_interiors.hpp): its whole pack switches through NativeInteriorTransaction.
std::string interior_refusal(const ModPackage& mod) {
    if (!mod.live_interior) return {};
    if (!native_interiors::armed())
        return "Restart required: live interior switching is unavailable (SL493: " + native_interiors::unavailable() +
               ")";
    return {};
}
// A DLC map change-set package (live_change_sets.hpp): its pack switches through NativeChangeSetTransaction.
std::string change_set_refusal(const ModPackage& mod) {
    if (!mod.live_change_set) return {};
    if (!native_change_sets::armed())
        return "Restart required: live DLC map switching is unavailable (SL497: " + native_change_sets::unavailable() +
               ")";
    return {};
}
// visual: why GTA's visualsettings.dat table cannot be switched live (empty: it can). Only mods that change that file
// become restart-only; their other visual files and every other mod keep switching live.
std::string unsupported(const Discovery& discovery, std::size_t index, const NativePackageFiles& files,
                        const MapRefusal& maps = {}, std::string_view visual = {}) {
    const auto& mod = discovery.packages.at(index);
    if (!mod.valid || !mod.scan_complete) return "Package scanning did not complete";
    if (mod.live_interior) return interior_refusal(mod);
    if (mod.live_change_set) return change_set_refusal(mod);
    bool any = false;
    for (const auto& file : discovery.candidates)
        if (file.mod_id == mod.id) {
            any = true;
            // A new archive mounted at startup; DLC registration cannot change while the game runs.
            if (auto pack = loose_dlc_target(discovery, file)) {
                if (auto sets = live_change_sets::find(discovery, mod.id); sets && !sets->refusal.empty())
                    return "Restart required: unpacked DLC pack " + *pack +
                           " (its map change sets do not switch live: " + sets->refusal + ")";
                if (auto interior = live_interiors::find(discovery, mod.id); interior && !interior->refusal.empty())
                    return "Restart required: unpacked DLC pack " + *pack +
                           " (interior does not switch live: " + interior->refusal + ")";
                return "Restart required: unpacked DLC pack " + *pack;
            }
            if (files.covers(file.relative_path)) {
                if (!visual.empty() && files.covers(file.relative_path, visual_settings_file))
                    return "Restart required: " + file.relative_path +
                           ": live visualsettings switching is unavailable (" + std::string(visual) + ")";
                continue;
            }
            if (!live_map_file(file.relative_path) || !maps) return "Restart required: " + file.relative_path;
            if (auto reason = maps(file); !reason.empty())
                return "Restart required: " + file.relative_path + ": " + reason;
        }
    return any ? "" : "No supported game files in this package";
}
// The package's own files that only the map transaction handles (not captured visual consumers).
std::vector<Override> map_files(const Discovery& discovery, std::size_t index, const NativePackageFiles& files) {
    std::vector<Override> result;
    if (discovery.packages.at(index).live_interior || discovery.packages.at(index).live_change_set) return result;
    for (const auto& file : discovery.candidates)
        if (file.mod_id == discovery.packages.at(index).id && !files.covers(file.relative_path) &&
            live_map_file(file.relative_path))
            result.push_back(file);
    return result;
}
bool has_visual_files(const Discovery& discovery, std::size_t index, const NativePackageFiles& files) {
    return std::any_of(discovery.candidates.begin(), discovery.candidates.end(), [&](const Override& file) {
        return file.mod_id == discovery.packages.at(index).id && files.covers(file.relative_path);
    });
}
// Startup-only packages (new archives, uncovered files): selecting them saves Enabled for the next launch instead.
bool restart_only(std::string_view reason) { return reason.starts_with("Restart required: "); }
struct Presentation {
    bool enabled = false, available = false, pending = false, restart = false;
    std::string detail = "Waiting for native settings";
    bool operator==(const Presentation&) const = default;
};
// running: the mounted generation; saved: [Mod:<folder>] Enabled for the next launch (only restart-only packages
// differ). idle: no live transaction is queued or running.
Presentation present(bool running, bool saved, std::string_view reason, bool profiled, bool idle) {
    if (!profiled) return {running, false, false, false, "Waiting for native settings"};
    auto later = restart_only(reason);
    Presentation item{later ? saved : running, idle && (reason.empty() || later), false, later && saved != running};
    if (item.restart)
        item.detail =
            std::format("{} for the next launch. Takes effect after restarting the game; select again to undo. {}",
                        saved ? "Enabled" : "Disabled", reason);
    else if (later)
        item.detail = std::format(
            "{} Takes effect after restarting the game. {}",
            saved ? "Enabled. Select to disable this mod." : "Disabled. Select to enable this mod.", reason);
    else
        item.detail = !reason.empty() ? std::string(reason)
                      : running       ? "Enabled. Select to disable this mod."
                                      : "Disabled. Select to enable this mod.";
    return item;
}
// Saves a restart-only choice with the live engine's atomic INI write; the running game is not touched. Returns
// the error (the previous choice stays saved and shown) or an empty string.
std::string save_for_restart(const fs::path& ini, ModPackage mod, bool enabled, bool running, const Trace& trace) {
    mod.enabled = enabled;
    try {
        persist_mod_enabled(ini, mod);
    } catch (const std::exception& e) {
        trace("WARN SL198 MOD {} Enabled={} could not be saved; previous choice kept: {}", mod.id, enabled ? 1 : 0,
              e.what());
        return std::format("Could not save SandLoader.ini: {}", e.what());
    }
    trace("SL109 MOD {} Enabled={} saved; {}", mod.id, enabled ? 1 : 0,
          enabled == running ? "matches the running game" : "applies after restart");
    return {};
}
}  // namespace
struct NativePackageRuntime::Impl {
    std::uint8_t* image;
    fs::path root, ini, cache;
    std::unique_ptr<live_cleanup::SessionLock> session_lock;
    Trace trace;
    Crypto crypto;
    NativeMounts mounts;
    std::function<void(const Bytes&)> apply_visual;
    std::unique_ptr<PackageGeneration> current, next;
    std::unique_ptr<NativePackageFiles> files;
    std::unique_ptr<NativeVisualTransaction> transaction;
    std::unique_ptr<NativeMapTransaction> map_transaction;
    std::unique_ptr<NativeMapCapability> map_capability;
    std::unique_ptr<native_interiors::NativeInteriorTransaction> interior_transaction;
    std::unique_ptr<native_change_sets::NativeChangeSetTransaction> change_set_transaction;
    std::string last_note;  // outcome of the last finished live interior or DLC map switch (row last_index)
    std::size_t last_index = SIZE_MAX;
    ULONGLONG drift_after = 0;
    std::set<std::string> drift_reported;
    std::unique_ptr<native_interiors::NativeInteriors> interiors_view;
    // SL111: whether GTA registered the maps of each unpacked DLC pack (logged on change, for 5 minutes).
    std::map<std::string, std::string> loose_reported;
    ULONGLONG loose_after = 0, loose_until = 0;
    std::string maps_unavailable = "not initialized";
    std::string visual_unavailable;  // GTA's visualsettings.dat table could not be validated (live_visual)
    PackageOperation operation;
    std::future<std::unique_ptr<PackageGeneration>> building;
    std::optional<std::size_t> active, queued;
    std::vector<std::string> reasons;
    std::vector<char> saved;  // next-launch Enabled of restart-only packages; tick thread only
    mutable std::mutex ui_mutex;
    std::vector<Presentation> presentation;
    bool armed = false, profiled = false, changed = false;
    unsigned generation = 0;
    ULONGLONG retry_after = 0;
    std::string last_error;
    Impl(std::uint8_t* base, const fs::path& game, const fs::path& config, const Discovery& discovery,
         const BuildResult& build, const Trace& sink, std::function<void(const Bytes&)> visual)
        : image(base),
          root(game),
          ini(config),
          trace(sink),
          crypto(Crypto::load(game / "SandLoader.keys", sink)),
          mounts(base, game),
          apply_visual(std::move(visual)),
          current(std::make_unique<PackageGeneration>(game, discovery, build, crypto)) {
        cache = layout::live(ini.parent_path()) / std::format("{}-{}", GetCurrentProcessId(), GetTickCount64());
        fs::create_directories(cache.parent_path());
        if (!fs::create_directory(cache)) throw std::runtime_error("live package session directory already exists");
        // Startup cleanup in other processes never deletes a session whose lock is held.
        session_lock = std::make_unique<live_cleanup::SessionLock>(cache);
        if (!session_lock->held())
            trace("WARN SL393 CLEANUP session lock unavailable win32={} session={}", GetLastError(), trace_path(cache));
        for (const auto& mod : discovery.packages) {
            presentation.push_back({mod.enabled, false, false, false, "Waiting for native settings"});
            saved.push_back(mod.enabled);
        }
    }
    NativePackageFiles::Paths resolver() {
        return [this](std::span<const std::string> paths) { return mounts.paths(paths); };
    }
    void show(std::string_view stage = {}) {
        std::lock_guard lock(ui_mutex);
        for (std::size_t i = 0; i < presentation.size(); ++i) {
            auto& item = presentation[i];
            auto before = item;
            item = present(current->discovery.packages[i].enabled, saved[i], profiled ? reasons[i] : std::string_view{},
                           profiled, !active && !queued);
            item.pending = active && *active == i;
            if (item.pending) item.detail = stage;
            if (!last_error.empty())
                item.detail += " Last operation: " + last_error;
            else if (!last_note.empty() && i == last_index && !item.pending)
                item.detail += " " + last_note;
            changed = changed || item != before;
        }
    }
    void report(const std::exception& e) {
        if (last_error != e.what()) {
            last_error = e.what();
            trace("ERROR LIVE package: {}", last_error);
            changed = true;
        }
    }
    MapRefusal map_refusal() {
        if (!maps_unavailable.empty())
            return [this](const Override&) {
                return "live map switching is unavailable (SL490: " + maps_unavailable + ")";
            };
        if (!map_capability) map_capability = std::make_unique<NativeMapCapability>(image, mounts);
        return [this](const Override& file) {
            auto reason = map_capability->refusal(file);
            trace.debug("SL401 LIVE MAP capability file={} live={} reason={}", file.relative_path, reason.empty(),
                        reason);
            return reason;
        };
    }
    void profile() {
        NativePackageFiles baseline(current->reader, current->reader, resolver());
        capture_supported(image, baseline);
        reasons.clear();
        auto maps = map_refusal();
        for (std::size_t i = 0; i < current->discovery.packages.size(); ++i) {
            reasons.push_back(unsupported(current->discovery, i, baseline, maps, visual_unavailable));
            trace.debug("LIVE package capability mod={} whole_package={} reason={}", current->discovery.packages[i].id,
                        reasons.back().empty(), reasons.back());
        }
        profiled = true;
        last_error.clear();
        show();
    }
    void save_for_next_launch(std::size_t index) {
        const auto& mod = current->discovery.packages.at(index);
        last_error = save_for_restart(ini, mod, !saved[index], mod.enabled, trace);
        if (last_error.empty()) saved[index] = !saved[index];
        show();
    }
    void start(std::size_t index) {
        auto state = current->discovery;
        auto& mod = state.packages.at(index);
        mod.enabled = !mod.enabled;
        auto output = cache / std::to_string(++generation);
        active = index;
        last_error.clear();
        last_note.clear();
        show("Building mod patches...");
        trace("LIVE package requested mod={} enabled={} generation={}", mod.id, mod.enabled, generation);
        building = std::async(std::launch::async, [this, state = std::move(state), output]() mutable {
            RawFileScope raw;
            fs::create_directories(output);
            state = resolve_package_state(std::move(state));
            // Share the loader's persistent cache instead of a throwaway one inside the session folder.
            auto cache_options = build_cache_options(ini);
            cache_options.directory = select_patch_directory(ini.parent_path()) / "buildcache";
            // Startup's loose DLC archives stay mounted; reuse them instead of packing copies into the session.
            cache_options.loose_dlc_directory = select_patch_directory(ini.parent_path()) / "loosedlc";
            // Likewise for packed archives rebuilt with NG tables: the game has the startup's file open; never replace it.
            cache_options.rebuilt_directory = select_patch_directory(ini.parent_path()) / "rebuilt";
            // The same served bytes as at startup: live-interior packs keep their script-managed maps.
            cache_options.live_interiors = native_interiors::armed();
            // Disabled DLC map packs stay mounted with identical bytes.
            cache_options.live_change_sets = native_change_sets::armed();
            auto build = build_patches(root, state, output, true, trace, {}, &cache_options);
            for (const auto& warning : build.diagnostics) trace("WARN LIVE package build: {}", warning);
            if (!build.failed_archives.empty())
                throw std::runtime_error("live package build rejected an archive; previous generation retained");
            return std::make_unique<PackageGeneration>(root, std::move(state), std::move(build), crypto);
        });
    }
    bool started() const { return transaction || map_transaction || interior_transaction || change_set_transaction; }
    std::string stage() const {
        if (change_set_transaction)
            if (auto text = change_set_transaction->stage(); !text.empty()) return text;
        if (interior_transaction && !operation.reverting)
            if (auto text = interior_transaction->stage(); !text.empty()) return text;
        if (map_transaction && !operation.reverting)
            if (auto text = map_transaction->stage(); !text.empty()) return text;
        return operation.reverting ? "Restoring previous mod state..." : "Applying mod files...";
    }
    void start_interior(const ModPackage& mod) {
        auto package = live_interiors::find(next->discovery, mod.id);
        if (!package) throw std::runtime_error("live interior package is missing from the next generation");
        try {
            trace("SL413 LIVE INTERIOR switch requested mod={} enabled={} maps={}", mod.id, mod.enabled,
                  package->maps.size());
            interior_transaction =
                std::make_unique<native_interiors::NativeInteriorTransaction>(image, *package, mod.enabled, trace);
        } catch (const std::exception& e) {
            if (restart_only(e.what())) {
                reasons[*active] = e.what();
                trace("WARN SL494 LIVE INTERIOR mod={} switches only after a restart: {}", mod.id, e.what());
            }
            throw;
        }
        operation = {[this] { return interior_transaction->apply(); },
                     [this] {
                         persist_mod_enabled(ini, next->discovery.packages.at(*active));
                         trace("LIVE package Enabled saved mod={} enabled={}", next->discovery.packages[*active].id,
                               next->discovery.packages[*active].enabled);
                     },
                     [this] { return interior_transaction->rollback(); }, [] {}};
    }
    void start_change_set(const ModPackage& mod) {
        auto package = live_change_sets::find(next->discovery, mod.id);
        if (!package) throw std::runtime_error("live DLC map package is missing from the next generation");
        try {
            // The mounted dlc.rpf must stay byte-identical: the game reads its map archives through the device it
            // opened at startup (the generated archive's folder is its content key).
            auto before = current->build.loose_dlc.find(package->archive),
                 after = next->build.loose_dlc.find(package->archive);
            if (before == current->build.loose_dlc.end() || after == next->build.loose_dlc.end() ||
                before->second != after->second)
                throw std::runtime_error("Restart required: " + package->archive +
                                         ": the pack's files changed since the game started");
            trace("SL423 LIVE CHANGESET switch requested mod={} enabled={} pack={} sets={}", mod.id, mod.enabled,
                  package->pack, package->sets.size());
            change_set_transaction = std::make_unique<native_change_sets::NativeChangeSetTransaction>(
                image, *package, mod.name, mod.enabled, trace);
        } catch (const std::exception& e) {
            if (restart_only(e.what())) {
                reasons[*active] = e.what();
                trace("WARN SL498 LIVE CHANGESET mod={} switches only after a restart: {}", mod.id, e.what());
            }
            throw;
        }
        operation = {[this] { return change_set_transaction->apply(); },
                     [this] {
                         persist_mod_enabled(ini, next->discovery.packages.at(*active));
                         trace("LIVE package Enabled saved mod={} enabled={}", next->discovery.packages[*active].id,
                               next->discovery.packages[*active].enabled);
                     },
                     [this] { return change_set_transaction->rollback(); }, [] {}};
    }
    void step() {
        if (!started()) {
            files = std::make_unique<NativePackageFiles>(current->reader, next->reader, resolver());
            capture_supported(image, *files);
            auto reason = unsupported(next->discovery, *active, *files, map_refusal(), visual_unavailable);
            if (!reason.empty()) throw std::runtime_error(reason);
            if (next->discovery.packages[*active].live_interior)
                start_interior(next->discovery.packages[*active]);
            else if (next->discovery.packages[*active].live_change_set)
                start_change_set(next->discovery.packages[*active]);
        }
        if (!started()) {
            auto maps = map_files(next->discovery, *active, *files);
            if (!maps.empty()) try {
                    trace("SL402 LIVE MAP switch requested mod={} files={}", next->discovery.packages[*active].id,
                          maps.size());
                    map_transaction = std::make_unique<NativeMapTransaction>(image, mounts, current->reader,
                                                                             next->reader, maps, crypto, trace);
                } catch (const std::exception& e) {
                    // Only discoverable from both generations' archives: the row becomes restart-only.
                    if (restart_only(e.what())) {
                        reasons[*active] = e.what();
                        trace("WARN SL491 LIVE MAP mod={} switches only after a restart: {}",
                              next->discovery.packages[*active].id, e.what());
                    }
                    throw;
                }
            operation = {// Maps first: their multi-frame unload must finish before visual consumers swap.
                         [this] {
                             return (!map_transaction || map_transaction->apply()) &&
                                    (!transaction || transaction->apply());
                         },
                         [this] {
                             persist_mod_enabled(ini, next->discovery.packages.at(*active));
                             trace("LIVE package Enabled saved mod={} enabled={}", next->discovery.packages[*active].id,
                                   next->discovery.packages[*active].enabled);
                         },
                         [this] {
                             return (!transaction || transaction->rollback()) &&
                                    (!map_transaction || map_transaction->rollback());
                         },
                         [this] {
                             if (transaction) transaction->finish();
                         }};
            // Map-only packages leave the visual consumers (and cloud suspension) untouched.
            // The untouched map transaction is discarded if the visual one cannot start.
            if (maps.empty() || has_visual_files(next->discovery, *active, *files)) try {
                    transaction = std::make_unique<NativeVisualTransaction>(image, *files, crypto, apply_visual, trace);
                } catch (...) {
                    map_transaction.reset();
                    throw;
                }
        }
        auto was_reverting = operation.reverting;
        operation.step();
        if (operation.reverting && !was_reverting) {
            last_error = operation.error;
            trace("ERROR LIVE package restoring previous generation: {}", last_error);
            if (map_transaction)
                trace("WARN SL492 LIVE MAP switch failed; restoring the previous maps: {}", last_error);
            if (interior_transaction)
                trace("WARN SL495 LIVE INTERIOR switch failed; restoring the previous state: {}", last_error);
            if (change_set_transaction)
                trace("WARN SL499 LIVE CHANGESET switch failed; restoring the previous state: {}", last_error);
        }
        if (!operation.finished) {
            show(stage());
            return;
        }
        auto reverted = operation.reverting;
        if (interior_transaction) {
            const auto& mod = next->discovery.packages[*active];
            last_note =
                reverted ? std::string{}
                : mod.enabled
                    ? "Switched on live: the interior appears when you approach it."
                    : "Switched off live: the interior is hidden (its files stay mounted until the game restarts).";
            trace("{} LIVE INTERIOR mod={} {}", reverted ? "SL415" : "SL414", mod.id,
                  reverted      ? "restored the previous state"
                  : mod.enabled ? "shown"
                                : "hidden");
            drift_reported.erase(mod.id);
        }
        if (change_set_transaction) {
            const auto& mod = next->discovery.packages[*active];
            last_note = reverted ? std::string{}
                        : mod.enabled
                            ? "Switched on live."
                            : "Switched off live (the DLC pack stays mounted, inactive, until the game restarts).";
            trace("{} LIVE CHANGESET mod={} {}", reverted ? "SL426" : "SL425", mod.id,
                  reverted      ? "kept the previous state"
                  : mod.enabled ? "on"
                                : "off");
            drift_reported.erase(mod.id);
        }
        if (interior_transaction || change_set_transaction) last_index = *active;
        if (map_transaction)
            trace("{} LIVE MAP mod={} {}", reverted ? "SL405" : "SL404", current->discovery.packages[*active].id,
                  reverted ? "restored the previous maps" : "maps switched");
        transaction.reset();
        map_transaction.reset();
        interior_transaction.reset();
        change_set_transaction.reset();
        files.reset();
        if (!reverted) {
            current = std::move(next);
            last_error.clear();
        }
        next.reset();
        trace("LIVE package finished mod={} enabled={} restored={}", current->discovery.packages[*active].id,
              current->discovery.packages[*active].enabled, reverted);
        active.reset();
        operation = {};
        show();
    }
    // A script, replay restore (ApplyIplSet 0x936610) or map change set may show or hide a live interior behind
    // SandLoader's back; reported once per package, never corrected (the player could be inside).
    // A DLC map pack whose applied change sets disagree with its Enabled state (replay playback of a clip, a trainer
    // calling ON_ENTER_MP/SP, a failed restore); reported once per package, never corrected.
    void check_change_set_drift() {
        if (!native_change_sets::armed()) return;
        try {
            native_change_sets::NativeChangeSets game(image);
            // Session loads revert and re-apply every pack behind their loading screen; only steady states count.
            if (!game.busy().empty()) return;
            for (const auto& package : current->discovery.live_change_sets) {
                if (!package.refusal.empty() || drift_reported.contains(package.mod_id)) continue;
                auto record = game.pack(package.name_hash);
                if (!record) continue;
                unsigned on = 0;
                for (const auto& set : package.sets)
                    on += game.applied(record, live_change_sets::group_map_sp, set.hash);
                auto enabled = native_change_sets::enabled(package.name_hash);
                if ((enabled && on == package.sets.size()) || (!enabled && !on)) continue;
                trace("WARN SL429 LIVE CHANGESET mod={} has {} of {} change sets applied although the mod is {} "
                      "(replay, a script or a failed restore changed it)",
                      package.mod_id, on, package.sets.size(), enabled ? "enabled" : "disabled");
                drift_reported.insert(package.mod_id);
            }
        } catch (const std::exception&) {}
    }
    void check_drift() {
        if (GetTickCount64() < drift_after) return;
        if (!native_interiors::armed() && !native_change_sets::armed()) return;
        drift_after = GetTickCount64() + 5000;
        check_change_set_drift();
        if (!native_interiors::armed()) return;
        try {
            if (!interiors_view) interiors_view = std::make_unique<native_interiors::NativeInteriors>(image);
            for (const auto& package : current->discovery.live_interiors) {
                if (!package.refusal.empty() || drift_reported.contains(package.mod_id)) continue;
                auto enabled = native_interiors::enabled(package.mod_id);
                for (const auto& map : package.maps) {
                    auto slot = interiors_view->slot(map.name);
                    if (!slot || interiors_view->maps().ignored(*slot) != enabled) continue;
                    trace("WARN SL418 LIVE INTERIOR mod={} map={} is {} although the mod is {} (a script, replay or "
                          "map change set changed it)",
                          package.mod_id, map.name, enabled ? "hidden" : "shown", enabled ? "enabled" : "disabled");
                    drift_reported.insert(package.mod_id);
                    break;
                }
            }
        } catch (const std::exception&) {}
    }
    std::optional<PackageFile> mounted(std::string_view logical) {
        const std::array paths{live_files::route_path(logical)};
        auto candidates = mounts.paths(paths);
        if (candidates.size() != 1) throw std::runtime_error("native mount result count changed");
        std::string order;
        for (const auto& path : candidates[0]) order += (order.empty() ? "" : ",") + path;
        auto file = current->reader.read_first(candidates[0]);
        trace.debug("LIVE mounted path={} source={} candidates={}", paths[0], file ? file->archive_path : "absent",
                    order);
        return file;
    }
    // A pack's YMAPs get map data slots only once GTA mounted it and a change set enabled its RPF files (for an MLO the
    // placing map also gets an interior proxy), so this shows in-game whether an unpacked DLC pack really loaded.
    void report_loose_dlc() {
        auto now = GetTickCount64();
        if (current->discovery.loose_dlc.empty() || now < loose_after || (loose_until && now > loose_until)) return;
        if (!loose_until) loose_until = now + 300000;
        loose_after = now + 5000;
        try {
            if (!interiors_view) {
                if (auto reason = native_interiors::unsupported(image); !reason.empty()) {
                    trace("WARN SL111 LOOSE DLC map registration check unavailable: {}", reason);
                    loose_until = 1;
                    return;
                }
                interiors_view = std::make_unique<native_interiors::NativeInteriors>(image);
            }
            for (const auto& pack : current->discovery.loose_dlc) {
                if (!pack.skipped.empty()) continue;
                std::string maps;
                unsigned registered = 0, total = 0;
                for (const auto& file : pack.files) {
                    auto leaf = lower_ascii(fs::path(file.relative_path).filename().string());
                    if (!leaf.ends_with(".ymap")) continue;
                    ++total;
                    auto stem = leaf.substr(0, leaf.size() - 5);
                    auto slot = interiors_view->slot(stem);
                    if (!slot) {
                        maps += " " + stem + "=absent";
                        continue;
                    }
                    ++registered;
                    maps += std::format(" {}=slot:{}{}{}", stem, *slot,
                                        interiors_view->maps().ignored(*slot) ? ",hidden" : "",
                                        interiors_view->proxy(*slot) ? ",interior" : "");
                }
                auto line =
                    std::format("SL111 LOOSE DLC pack={} maps_registered={}/{}{}", pack.pack, registered, total, maps);
                if (loose_reported[pack.pack] != line) {
                    trace("{}", line);
                    loose_reported[pack.pack] = line;
                }
            }
        } catch (const std::exception& e) {
            trace("WARN SL111 LOOSE DLC map registration check failed: {}", e.what());
            loose_until = 1;
        }
    }
    bool tick() {
        changed = false;
        try {
            if (!armed) {
                live_files::initialize(image, cache / "files", crypto, trace);
                native_work::initialize(image);
                native_clouds::initialize(image);
                // Any guard mismatch keeps map files restart-only; visual switching is unaffected.
                try {
                    maps_unavailable = NativeMapData::unsupported(image);
                    // The manifest hook is only installed when some package carries map files.
                    auto any_maps =
                        std::any_of(current->discovery.candidates.begin(), current->discovery.candidates.end(),
                                    [](const Override& file) { return live_map_file(file.relative_path); });
                    if (maps_unavailable.empty() && any_maps && !arm_manifest_suppression(image))
                        maps_unavailable = "manifest callback differs";
                } catch (const std::exception& e) { maps_unavailable = e.what(); }
                if (maps_unavailable.empty())
                    trace("SL400 LIVE MAP guards matched; replacements of simple maps can switch live");
                else
                    trace("WARN SL490 LIVE MAP switching disabled; map files stay restart-only: {}", maps_unavailable);
                // Collisions (phase 7) need their own guards; a mismatch leaves every other live feature as it is.
                if (maps_unavailable.empty()) {
                    std::string collision;
                    try {
                        collision = NativeBounds::unsupported(image);
                    } catch (const std::exception& e) { collision = e.what(); }
                    if (collision.empty())
                        trace("SL430 LIVE COLLISION guards matched; edited existing .ybn switch live with their map "
                              "archive");
                    else
                        trace("WARN SL438 LIVE COLLISION switching disabled; changed .ybn stay restart-only, unchanged "
                              "ones are only waited for: {}",
                              collision);
                }
                armed = true;
            }
            if (!profiled) {
                if (GetTickCount64() < retry_after) return false;
                retry_after = GetTickCount64() + 1000;
                native_work::run_if_idle([this] { profile(); });
                return changed;
            }
            std::optional<std::size_t> request;
            {
                std::lock_guard lock(ui_mutex);
                request = std::exchange(queued, std::nullopt);
            }
            if (request && restart_only(reasons[*request]))
                save_for_next_launch(*request);
            else if (request)
                start(*request);
            if (building.valid()) {
                if (building.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return changed;
                next = building.get();
                show("Waiting for streaming work to finish...");
            }
            if (next)
                native_work::run_if_idle([this] { step(); });
            else if (!active && !building.valid()) {
                check_drift();
                report_loose_dlc();
            }
        } catch (const std::exception& e) {
            report(e);
            // A live transaction owns suspended consumers and must be retried, not destroyed.
            if (!started()) {
                files.reset();
                next.reset();
                active.reset();
            }
            show(started() ? "Recovering mod state..." : "");
        }
        return changed;
    }
};
NativePackageRuntime::NativePackageRuntime(std::uint8_t* image, const fs::path& root, const fs::path& ini,
                                           const Discovery& discovery, const BuildResult& build, const Trace& trace,
                                           std::function<void(const Bytes&)> visual)
    : impl_(std::make_unique<Impl>(image, root, ini, discovery, build, trace, std::move(visual))) {}
NativePackageRuntime::~NativePackageRuntime() = default;
bool NativePackageRuntime::tick() { return impl_->tick(); }
void NativePackageRuntime::request(std::size_t index) {
    std::lock_guard lock(impl_->ui_mutex);
    if (index >= impl_->presentation.size() || !impl_->presentation[index].available || impl_->queued) return;
    impl_->queued = index;
    for (auto& item : impl_->presentation) item.available = false;
    impl_->presentation[index].pending = true;
    impl_->presentation[index].detail = "Mod toggle queued...";
}
std::string NativePackageRuntime::status(std::size_t index) const {
    std::lock_guard lock(impl_->ui_mutex);
    return index < impl_->presentation.size() ? impl_->presentation[index].detail : "";
}
std::optional<PackageFile> NativePackageRuntime::mounted(std::string_view logical) { return impl_->mounted(logical); }
void NativePackageRuntime::refuse_visual(std::string reason) {
    // Same thread as tick(): the next tick profiles again with the refusal.
    impl_->visual_unavailable = std::move(reason);
    impl_->profiled = false;
}
std::optional<mods_ui::ToggleState> NativePackageRuntime::toggle_state(std::size_t index) const {
    std::lock_guard lock(impl_->ui_mutex);
    if (index >= impl_->presentation.size()) return std::nullopt;
    const auto& item = impl_->presentation[index];
    return mods_ui::ToggleState{item.enabled, item.available, item.pending, item.restart};
}
}  // namespace sandloader
