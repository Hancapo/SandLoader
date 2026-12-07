#pragma once
#include "native_package_files.hpp"
#include <functional>
#include <memory>

namespace sandloader {
// Game-thread transaction. Caller initializes live_files after constructing its
// long-lived NativeMounts, and establishes render/placement/catalog exclusion at
// every call. Files/readers and the visualsettings callback must outlive this object.
// Keep the object until finish succeeds; pending streaming must not be abandoned.
class NativeVisualTransaction {
    struct Impl;
    std::unique_ptr<Impl> impl_;

public:
    NativeVisualTransaction(std::uint8_t* verified_image, NativePackageFiles&, const Crypto&,
                            std::function<void(const Bytes&)> apply_visualsettings, const Trace& trace = {});
    ~NativeVisualTransaction();
    // True means all consumers accepted the next state, with old state retained.
    bool apply();
    // Use after apply or persistence fails. May await original YTYP reload.
    bool rollback();
    // After successful persistence (or rollback), retire inactive state and resume.
    // If resume fails, retain this object and retry finish; rollback is then unavailable.
    void finish();
};
}  // namespace sandloader
