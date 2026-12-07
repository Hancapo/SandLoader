#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>

namespace sandloader {
class Crypto;
// Coordinate one cloud archive while the caller keeps clouds/catalog writers
// suspended and retires render/placement readers. Poll only at the safe boundary.
// Keep this object for whole-package rollback; destroy only after apply or rollback
// completes, before resuming consumers. The caller must publish the matching file
// generation before apply/rollback; this object does not publish XML/file routes.
class NativeCloudArchiveChange {
    struct Impl;
    std::unique_ptr<Impl> impl_;

public:
    NativeCloudArchiveChange(std::uint8_t* verified_image, std::string_view type_name,
                             const std::filesystem::path& current_snapshot, const std::filesystem::path& next_snapshot,
                             const Crypto&);
    ~NativeCloudArchiveChange();
    // Retire original resources before staging dependent settings, without switching sources.
    bool retire();
    // False means resources or asynchronous type loading are still pending.
    bool apply();
    // Also required after apply throws; may need multiple safe-boundary calls.
    bool rollback();
};
}  // namespace sandloader
