#pragma once
#include "live_files.hpp"
#include "sandloader/package_state.hpp"
#include <array>
#include <functional>
#include <map>

namespace sandloader {
// Capture on the game thread using NativeMounts::paths. Readers and the native
// mount resolver must outlive this transaction and represent immutable generations.
class NativePackageFiles {
    struct Snapshot {
        std::vector<std::string> candidates;
        std::array<std::optional<PackageFile>, 2> winners;
    };

public:
    using Paths = std::function<std::vector<std::vector<std::string>>(std::span<const std::string>)>;

private:
    PackageReader &current_, &next_;
    Paths paths_;
    std::map<std::string, Snapshot> snapshots_;

public:
    NativePackageFiles(PackageReader& current, PackageReader& next, Paths paths);
    // Captures both winners together; failed batches add nothing. Absence is retained.
    void capture(std::span<const std::string> paths);
    Bytes read(std::string_view path, bool next);
    // Same bytes used by native settings staging, ready for live_files::stage.
    std::vector<live_files::File> files(bool next) const;
    void verify_mounts() const;
    // True only when this exact override is represented by a captured consumer.
    bool covers(std::string_view archive_path) const;
    // True when this override is one of the captured mount candidates of that logical file (e.g. visualsettings.dat).
    bool covers(std::string_view archive_path, std::string_view logical) const;
};
}  // namespace sandloader
