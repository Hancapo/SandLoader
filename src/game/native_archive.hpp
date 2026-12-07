#pragma once
#include "sandloader/loader.hpp"
#include <memory>

namespace sandloader {
class Crypto;
// Stage on the game thread from an immutable standalone RPF snapshot. The caller
// owns request suspension, archive closure, content registration and retirement.
class NativeArchiveSource {
    struct Impl;
    std::unique_ptr<Impl> impl_;

public:
    NativeArchiveSource(std::uint8_t* verified_image, std::uint16_t archive, const fs::path& snapshot, const Crypto&);
    ~NativeArchiveSource();
    // Both directions require a closed, unloaded archive with no requests/refs.
    // Collection, archive and resource IDs are retained; this does not reopen it.
    void commit();
    void rollback();
};
// Runs after consumers/IO have drained, with catalog writers and requests paused.
// Current and next snapshots come from the same package-resolution transaction.
// retain_manifest: both snapshots carry a byte-identical _manifest.ymf whose data the game
// already appended when this archive was first registered; its re-read is suppressed during
// directory registration (requires arm_manifest_suppression). Otherwise a manifest is refused.
class NativeArchiveChange {
    struct Impl;
    std::unique_ptr<Impl> impl_;

public:
    NativeArchiveChange(std::uint8_t* verified_image, std::uint16_t archive, const fs::path& current_snapshot,
                        const fs::path& next_snapshot, const Crypto&, bool retain_manifest = false);
    ~NativeArchiveChange();
    void commit();
    void rollback();
    // Registration-mode reason this archive cannot be rebound, or empty. Game thread.
    static std::string unsupported(std::uint8_t* verified_image, std::uint16_t archive);
    // Packfile device of a registered archive record (for NativeMounts::archive_path).
    static const void* packfile(std::uint8_t* verified_image, std::uint16_t archive);
};
// Hooks the post-directory manifest callback once so a retained manifest is not appended
// twice. False when the callback bytes or the archive interface differ (live maps stay off).
bool arm_manifest_suppression(std::uint8_t* verified_image);
// Whether this thread is inside a manifest suppression scope (a map change set must not run then: it relies on
// the post-load manifest read).
bool manifest_suppression_active();
}  // namespace sandloader
