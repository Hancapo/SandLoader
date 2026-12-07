#include "native_settings_batch.hpp"
#include "native_settings.hpp"
#include "native_package_files.hpp"
#include <algorithm>
#include <stdexcept>
#include <variant>

namespace sandloader {
namespace {
struct SettingsCatalog {
    std::vector<std::string> cycles, modifiers, weather, time, fire;
    bool operator==(const SettingsCatalog&) const = default;
};
SettingsCatalog settings_catalog(const NativeSettings& native) {
    return {native.timecycle_paths(), native.datafile_paths(28), native.datafile_paths(29), native.datafile_paths(43),
            native.datafile_paths(172)};
}
template <class Settings, class Add>
void stage_settings_batch(Settings& native, const SettingsCatalog& catalog, const NativeSettingsBatch::Read& read,
                          Add add) {
    if (!read || catalog.time.size() != 1 || catalog.weather.empty())
        throw std::runtime_error("live settings require a resolver and registered weather/time files");
    auto pair = [&](std::string_view path) { return std::pair{read(path, false), read(path, true)}; };
    for (auto path :
         {"common:/data/cpqsmix_ssaosettings.xml", "common:/data/hbaosettings.xml", "common:/data/playerswitch.meta",
          "common:/data/watertune.xml", "common:/data/watertune_heistisland.xml"}) {
        auto [before, after] = pair(path);
        if (before != after)
            if (auto change = native.stage_scalar(path, after)) add(std::move(*change));
    }
    for (auto path : {"common:/data/lensflare_m.xml", "common:/data/lensflare_f.xml", "common:/data/lensflare_t.xml",
                      "common:/data/effects/vfxlightningsettings.xml"}) {
        auto [before, after] = pair(path);
        if (before != after) add(native.stage_owned(path, after));
    }
    for (std::size_t i = 0; i < catalog.cycles.size(); ++i) {
        auto [before, after] = pair(catalog.cycles[i]);
        if (before != after) try {
                add(native.stage_timecycle(i, after));
            } catch (const std::exception& e) { throw std::runtime_error(catalog.cycles[i] + ": " + e.what()); }
    }
    auto files = [&](const std::vector<std::string>& paths) {
        std::pair<std::vector<Bytes>, std::vector<Bytes>> result;
        for (const auto& path : paths) {
            auto [before, after] = pair(path);
            result.first.push_back(std::move(before));
            result.second.push_back(std::move(after));
        }
        return result;
    };
    auto [old_fire, new_fire] = files(catalog.fire);
    if (old_fire != new_fire) add(native.stage_fire(new_fire));
    auto [old_mods, new_mods] = files(catalog.modifiers);
    if (old_mods != new_mods) add(native.stage_modifiers(old_mods, new_mods));
    auto [old_time, new_time] = pair(catalog.time.front());
    if (old_time != new_time)
        for (auto& change : native.stage_time(new_time)) add(std::move(change));
    auto [old_weather, new_weather] = files(catalog.weather);
    // Unchanged weather.xml can still refer to changed particle files.
    for (auto& change : native.stage_weather(old_weather, new_weather, read)) add(std::move(change));
    auto [old_keys, new_keys] = pair("common:/data/cloudkeyframes.xml");
    if (old_keys != new_keys) add(native.stage_cloud_keyframes(old_keys, new_keys));
    auto [old_hats, new_hats] = pair("commoncrc:/data/clouds.xml");
    if (old_hats != new_hats) add(native.stage_cloud_hats(old_hats, new_hats));
}
class SettingsChanges {
    using Change =
        std::variant<NativeScalarChange, std::unique_ptr<NativeOwnedChange>, std::unique_ptr<NativeModifierChange>>;
    std::vector<Change> changes_;
    std::size_t applied_ = 0;
    bool needs_rollback_ = false;
    void operate(std::size_t index, bool commit) {
        std::visit(
            [&](auto& value) {
                auto& change = [&]() -> auto& {
                    if constexpr (std::is_same_v<std::decay_t<decltype(value)>, NativeScalarChange>)
                        return value;
                    else
                        return *value;
                }();
                if (commit)
                    change.commit();
                else
                    change.rollback();
            },
            changes_[index]);
    }

public:
    void add(Change change) {
        if (applied_) throw std::runtime_error("cannot extend committed settings");
        std::visit(
            [](auto& value) {
                if constexpr (!std::is_same_v<std::decay_t<decltype(value)>, NativeScalarChange>)
                    if (!value) throw std::runtime_error("native settings staging returned no change");
            },
            change);
        changes_.push_back(std::move(change));
    }
    void commit() {
        if (needs_rollback_) throw std::runtime_error("settings rollback must finish before committing");
        try {
            while (applied_ < changes_.size()) {
                auto index = applied_++;
                operate(index, true);
            }
        } catch (...) {
            needs_rollback_ = true;
            auto error = std::current_exception();
            try {
                rollback();
            } catch (const std::exception& recovery) {
                throw std::runtime_error(std::string("settings commit and rollback failed: ") + recovery.what());
            }
            std::rethrow_exception(error);
        }
    }
    void rollback() {
        needs_rollback_ = true;
        while (applied_) {
            operate(applied_ - 1, false);
            --applied_;
        }
        needs_rollback_ = false;
    }
};
}  // namespace
struct NativeSettingsBatch::Impl {
    NativeSettings native;
    SettingsCatalog catalog;
    SettingsChanges changes;
    std::optional<NativeScalarChange> weather_duration;
    NativePackageFiles* files = nullptr;
    void verify() const {
        if (files) files->verify_mounts();
        if (settings_catalog(native) != catalog)
            throw std::runtime_error("native settings catalog changed during transaction");
    }
    Impl(std::uint8_t* image, const Read& read) : native(image), catalog(settings_catalog(native)) {
        stage_settings_batch(native, catalog, read, [this](auto change) { changes.add(std::move(change)); });
        verify();
    }
};
NativeSettingsBatch::NativeSettingsBatch(std::uint8_t* image, const Read& read)
    : impl_(std::make_unique<Impl>(image, read)) {}
NativeSettingsBatch::NativeSettingsBatch(std::uint8_t* image, NativePackageFiles& files)
    : NativeSettingsBatch(image, [&files](std::string_view path, bool next) { return files.read(path, next); }) {
    impl_->files = &files;
    files.verify_mounts();
}
NativeSettingsBatch::~NativeSettingsBatch() = default;
void NativeSettingsBatch::capture_baseline(std::uint8_t* image, NativePackageFiles& files) {
    NativeSettings native(image);
    auto catalog = settings_catalog(native);
    // Supplying the same generation skips owned-cloud staging and visits particle paths.
    stage_settings_batch(
        native, catalog, [&files](std::string_view path, bool) { return files.read(path, false); }, [](auto) {});
    files.verify_mounts();
}
void NativeSettingsBatch::commit() {
    impl_->verify();
    impl_->changes.commit();
}
void NativeSettingsBatch::refresh_weather_duration() {
    impl_->verify();
    if (!impl_->weather_duration) impl_->weather_duration = impl_->native.stage_weather_duration();
    impl_->weather_duration->commit();
}
void NativeSettingsBatch::rollback() {
    impl_->verify();
    if (impl_->weather_duration) impl_->weather_duration->rollback();
    impl_->changes.rollback();
}
}  // namespace sandloader
