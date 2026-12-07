#pragma once
#include "native_archetypes.hpp"
#include <cstdint>
#include <memory>

namespace sandloader {
// Arm after archive registration settles, before requesting the replacement YTYP.
// Caller suspends cloud consumers/catalog writers until this capture and any
// staged model change retire. Cancel/drain pending streaming before destruction.
class NativeMapTypeCapture {
    friend class NativeCloudArchiveChange;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    void finish_restoration();

public:
    NativeMapTypeCapture(std::uint8_t* verified_image, std::uint16_t owner);
    ~NativeMapTypeCapture();
    NativeMapTypeCapture(const NativeMapTypeCapture&) = delete;
    NativeMapTypeCapture& operator=(const NativeMapTypeCapture&) = delete;
    // Request asynchronously after the old contents unload and the new archive registers.
    void request();
    // Cancel/drain before destruction on failure. False means native work/refs remain.
    // Keep consumers suspended; a cancelled capture cannot be requested again.
    bool cancel();
    // FinishLoading returned; streaming may still be finishing its outer callback.
    bool finished() const;
    // Call once streaming reports loaded/resident at the suspended safe boundary.
    std::unique_ptr<NativeArchetypeChange> stage();
};
}  // namespace sandloader
