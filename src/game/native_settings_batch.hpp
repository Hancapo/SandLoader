#pragma once
#include "sandloader/loader.hpp"
#include <functional>
#include <memory>

namespace sandloader {
class NativePackageFiles;
// Stages the XML/DAT settings consumers together. The caller resolves immutable
// current/next generations, suspends clouds and owns reader retirement throughout
// staging, commit/rollback and destruction. Visualsettings and RPFs are separate.
class NativeSettingsBatch {
    struct Impl;
    std::unique_ptr<Impl> impl_;

public:
    using Read = std::function<Bytes(std::string_view, bool next)>;
    // Resolve consumer paths (including weather children) without changing live state.
    static void capture_baseline(std::uint8_t* verified_image, NativePackageFiles&);
    NativeSettingsBatch(std::uint8_t* verified_image, const Read&);
    // Files must outlive the batch; mount order is rechecked before commit/rollback.
    NativeSettingsBatch(std::uint8_t* verified_image, NativePackageFiles&);
    ~NativeSettingsBatch();
    void commit();
    // Visualsettings reload updates weather.CycleDuration after the weather table is committed.
    void refresh_weather_duration();
    void rollback();
};
}  // namespace sandloader
