#include "native_visual_transaction.hpp"
#include "native_settings_batch.hpp"
#include "native_cloud_archive.hpp"
#include "native_clouds.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>

namespace sandloader {
namespace {
struct VisualTransaction {
    std::function<bool()> ready, retire;
    std::function<void()> stage, transition;
    std::function<bool()> archive;
    std::function<void()> commit_tables, restore_tables, restore_routes;
    std::function<bool()> restore_archive;
    std::function<void()> cleanup, resume;
    bool drained = false, staged = false, tables_started = false, applied = false, restored = false;
    bool failed = false, reverting = false, irreversible = false, retired = false, finished = false;
    bool apply() {
        if (failed || reverting) throw std::runtime_error("visual transaction requires rollback");
        if (applied) return true;
        try {
            if (!ready()) return false;
            if (!drained) {
                if (!retire()) return false;
                drained = true;
            }
            if (!staged) {
                stage();
                transition();
                staged = true;
            }
            if (!archive()) return false;
            tables_started = true;
            commit_tables();
            applied = true;
            return true;
        } catch (...) {
            failed = true;
            throw;
        }
    }
    bool rollback() {
        if (irreversible) throw std::runtime_error("visual state already finalized; cloud resume must finish");
        reverting = true;
        if (restored) return true;
        if (!ready()) return false;
        if (tables_started) {
            restore_tables();
            tables_started = false;
        }
        restore_routes();
        if (!restore_archive()) return false;
        restored = true;
        return true;
    }
    void finish() {
        if (finished) return;
        if (!(reverting ? restored : applied) || (failed && !restored))
            throw std::runtime_error("visual transaction is still pending");
        irreversible = true;
        if (!retired) {
            cleanup();
            retired = true;
        }
        resume();
        finished = true;
    }
};
constexpr std::string_view cloud_path = "platform:/levels/gta5/cloudhats/v_clouds.rpf";
constexpr std::string_view visual_path = "commoncrc:/data/visualsettings.dat";
}  // namespace
struct NativeVisualTransaction::Impl {
    std::uint8_t* image;
    NativePackageFiles& files;
    std::function<void(const Bytes&)> apply_visual;
    Trace trace;
    Bytes old_visual, new_visual, new_cloud;
    live_files::Generation before_routes, expected_routes, transition_routes, next_routes;
    std::unique_ptr<native_clouds::LayerSuspension> layers;
    std::unique_ptr<NativeCloudArchiveChange> cloud;
    std::unique_ptr<NativeSettingsBatch> settings;
    bool layers_released = false, visual_attempted = false, archive_started = false;
    VisualTransaction transaction;
    void publish(const live_files::Generation& routes) {
        if (live_files::current() != expected_routes)
            throw std::runtime_error("live file routes changed during visual transaction");
        if (routes != expected_routes) {
            live_files::publish(routes);
            expected_routes = routes;
        }
    }
    bool release_layers() {
        if (!layers) {
            layers = std::make_unique<native_clouds::LayerSuspension>();
            trace("LIVE package releasing cloud layers");
        }
        if (!layers_released) {
            if (!layers->release()) return false;
            layers_released = true;
        }
        return true;
    }
    Impl(std::uint8_t* base, NativePackageFiles& input, const Crypto& crypto, std::function<void(const Bytes&)> visual,
         const Trace& sink)
        : image(base),
          files(input),
          apply_visual(std::move(visual)),
          trace(sink),
          before_routes(live_files::current()),
          expected_routes(before_routes) {
        if (!apply_visual) throw std::runtime_error("visual transaction requires the visualsettings adapter");
        const std::array initial_paths{std::string(visual_path), std::string(cloud_path),
                                       std::string("platform:/movies/rockstar_logos.bik")};
        files.capture(initial_paths);
        files.verify_mounts();
        old_visual = files.read(visual_path, false);
        new_visual = files.read(visual_path, true);
        auto old_cloud = files.read(cloud_path, false);
        new_cloud = files.read(cloud_path, true);
        if (old_cloud != new_cloud) {
            auto old_sources = live_files::stage(files.files(false)),
                 new_sources = live_files::stage(files.files(true));
            cloud = std::make_unique<NativeCloudArchiveChange>(
                image, "v_clouds.ytyp", live_files::snapshot_path(old_sources, cloud_path),
                live_files::snapshot_path(new_sources, cloud_path), crypto);
        }
        transaction = {[] { return native_clouds::ready(); },
                       [this] { return release_layers() && (!cloud || cloud->retire()); },
                       [this] {
                           trace("LIVE package staging settings and file routes");
                           settings = std::make_unique<NativeSettingsBatch>(image, files);
                           auto transition = files.files(false);
                           for (auto& file : transition)
                               if (file.path == cloud_path) file.bytes = new_cloud;
                           transition_routes = live_files::stage(transition);
                           next_routes = live_files::stage(files.files(true));
                           files.verify_mounts();
                       },
                       [this] { publish(transition_routes); },
                       [this] {
                           if (!archive_started) {
                               archive_started = true;
                               trace("LIVE package applying cloud archive");
                           }
                           return !cloud || cloud->apply();
                       },
                       [this] {
                           files.verify_mounts();
                           publish(next_routes);
                           settings->commit();
                           if (old_visual != new_visual) {
                               visual_attempted = true;
                               apply_visual(new_visual);
                           }
                           settings->refresh_weather_duration();
                           trace("LIVE package consumers applied; awaiting enabled-state persistence");
                       },
                       [this] {
                           if (visual_attempted) {
                               apply_visual(old_visual);
                               visual_attempted = false;
                           }
                           if (settings) settings->rollback();
                       },
                       [this] { publish(before_routes); },
                       [this] {
                           // A request-clear failure can occur after layers transferred their refs.
                           if (layers && !release_layers()) return false;
                           return !cloud || cloud->rollback();
                       },
                       [this] {
                           settings.reset();
                           cloud.reset();
                           trace("LIVE package inactive state retired");
                       },
                       [this] {
                           native_clouds::resume([this] {
                               if (layers_released) layers->restore();
                           });
                           layers.reset();
                           trace("LIVE package cloud consumers resumed");
                       }};
        native_clouds::initialize(image);
        trace("LIVE package cloud suspension requested");
        native_clouds::pause();
    }
};
NativeVisualTransaction::NativeVisualTransaction(std::uint8_t* image, NativePackageFiles& files, const Crypto& crypto,
                                                 std::function<void(const Bytes&)> visual, const Trace& trace)
    : impl_(std::make_unique<Impl>(image, files, crypto, std::move(visual), trace)) {}
NativeVisualTransaction::~NativeVisualTransaction() = default;
bool NativeVisualTransaction::apply() { return impl_->transaction.apply(); }
bool NativeVisualTransaction::rollback() { return impl_->transaction.rollback(); }
void NativeVisualTransaction::finish() { impl_->transaction.finish(); }
}  // namespace sandloader
