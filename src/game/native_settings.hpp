#pragma once
#include "sandloader/loader.hpp"
#include "native_modifiers.hpp"
#include <memory>

namespace sandloader {
// Commit/rollback must run at the verified render-done boundary, with callers serialized.
struct NativeScalarChange {
    void* target = nullptr;
    Bytes before, after;
    bool applied = false;
    const std::uint32_t* water_region = nullptr;
    std::uint32_t expected_region = 0;
    void commit();
    void rollback();
};
// Retain the change until readers of the replaced arrays have drained. Its destructor
// releases the inactive object (new after rollback, old after a successful commit).
// Explicit field ranges swap only metadata/owned arrays, preserving live manager state.
class NativeOwnedChange {
    void* target_;
    Bytes inactive_, expected_;
    void (*destroy_)(void*);
    std::vector<std::pair<std::size_t, std::size_t>> fields_;
    bool applied_ = false;
    void swap_objects();

public:
    NativeOwnedChange(void* target, std::size_t size, void (*construct)(void*), void (*destroy)(void*),
                      std::span<const std::pair<std::size_t, std::size_t>> fields = {});
    ~NativeOwnedChange();
    NativeOwnedChange(const NativeOwnedChange&) = delete;
    NativeOwnedChange& operator=(const NativeOwnedChange&) = delete;
    void* staged_object() { return inactive_.data(); }
    void commit();
    void rollback();
};
class NativeSettings {
    std::uint8_t* image_;
    void* parser() const;

public:
    explicit NativeSettings(std::uint8_t* verified_image);
    // Run on the game thread. Null means an inactive water region; its route still needs updating.
    std::optional<NativeScalarChange> stage_scalar(std::string_view virtual_path, const Bytes& xml) const;
    std::unique_ptr<NativeOwnedChange> stage_owned(std::string_view virtual_path, const Bytes& xml) const;
    std::vector<std::string> timecycle_paths() const;
    NativeScalarChange stage_timecycle(std::size_t index, const Bytes& xml) const;
    // Native consumer order: 27/28/29 forward, 43 first only, 172 reverse.
    std::vector<std::string> datafile_paths(unsigned type) const;
    NativeScalarChange stage_fire(std::span<const Bytes> files_in_native_order) const;
    // One transaction must commit/roll back every returned range together.
    std::vector<NativeScalarChange> stage_time(const Bytes& xml) const;
    // The reader resolves both generations of referenced particle files; true means next.
    std::vector<NativeScalarChange>
    stage_weather(std::span<const Bytes> current_files, std::span<const Bytes> next_files,
                  const std::function<Bytes(std::string_view, bool)>& read_particle) const;
    NativeScalarChange stage_weather_duration() const;
    std::unique_ptr<NativeModifierChange> stage_modifiers(std::span<const Bytes> current_files,
                                                          std::span<const Bytes> next_files) const;
    std::unique_ptr<NativeOwnedChange> stage_cloud_keyframes(const Bytes& current, const Bytes& next) const;
    // Requires clouds suspended and native streaming/render references drained by the caller.
    std::unique_ptr<NativeOwnedChange> stage_cloud_hats(const Bytes& current, const Bytes& next) const;
    bool cloud_hats_idle() const;
};
}  // namespace sandloader
