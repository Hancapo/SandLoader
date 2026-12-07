#pragma once
#include "native_map_data.hpp"
#include "native_mounts.hpp"
#include "sandloader/package_state.hpp"
#include <memory>

namespace sandloader {
// Files live map switching handles: replacements of existing simple .ymap files (and of existing
// interiors' maps keeping their instance), of the .ytd/.ydr/.ydd their entities use, of streamed
// .ytyp files keeping their archetypes and of existing .ybn collisions keeping their slot's box and
// class (phase 7). Everything else stays restart-only.
bool live_map_file(std::string_view relative_path);
// Profile-time check of one package file against the running game (game thread).
class NativeMapCapability {
    std::uint8_t* image_;
    const NativeMounts& mounts_;
    NativeMapData maps_;
    NativeStreaming streaming_;
    std::string interiors_unavailable_;
    std::string bounds_unavailable_;  // NativeBounds::unsupported (SL438): changed .ybn stay restart-only
    std::string inspect(const Override&) const;

public:
    NativeMapCapability(std::uint8_t* verified_image, const NativeMounts&);
    // Empty when the file can switch live; otherwise the phrase after "Restart required: <file>: ".
    std::string refusal(const Override&) const;
};
// Multi-frame switch of the archives that hold a package's map files. Construct, apply and roll
// back only at the render-done safe point under the native_work lease; never blocks on streaming.
// Throws "Restart required: ..." from the constructor when the generations differ in a way only a
// restart can apply (added files, manifest changes, unsupported map content).
class NativeMapTransaction {
    struct Impl;
    std::unique_ptr<Impl> impl_;

public:
    NativeMapTransaction(std::uint8_t* verified_image, const NativeMounts&, PackageReader& current, PackageReader& next,
                         std::span<const Override> package_files, const Crypto&, const Trace&);
    ~NativeMapTransaction();
    // False while maps unload, assets retire or maps reload; throws on refusal or timeout.
    bool apply();
    // Restores the previous archive sources and streamability; may take several frames.
    bool rollback();
    // "Waiting: move away from the interior (...)" while an existing interior is still in use, else empty.
    std::string stage() const;
};
}  // namespace sandloader
