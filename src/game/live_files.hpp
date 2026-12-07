#pragma once
#include "sandloader/loader.hpp"
#include "sandloader/crypto.hpp"
#include <memory>
#include <stdexcept>

namespace sandloader::live_files {
inline std::string route_path(std::string_view input) {
    if (input.empty() || input.size() >= 256 || input.find('\0') != std::string_view::npos)
        throw std::runtime_error("invalid live file path length");
    auto path = normalize_hook_path(input);
    if (!path.starts_with("common:/") && !path.starts_with("commoncrc:/") && !path.starts_with("platform:/") &&
        !path.starts_with("platformcrc:/"))
        throw std::runtime_error("unsupported live file mount");
    if (path.ends_with('/') || path.find("//") != std::string::npos)
        throw std::runtime_error("live file path must name one file");
    for (const auto& part : fs::path(path))
        if (part == "." || part == "..") throw std::runtime_error("relative traversal in live file path");
    return path;
}
struct File {
    std::string path;
    std::optional<Bytes> bytes;
};
struct Routes;
using Generation = std::shared_ptr<const Routes>;
// Installs an initially empty read-only resolver. Crypto must survive for the process.
void initialize(std::uint8_t* verified_image, const fs::path& cache, const Crypto&, const Trace&);
// Stages a complete route set. OPEN RPF inputs become NG snapshots retaining the logical filename.
// Null bytes mask an absent desired file; staging does not change active routes.
Generation stage(std::span<const File>);
// Physical immutable blob used by a staged route, even before publication.
fs::path snapshot_path(const Generation&, std::string_view virtual_path);
// Immutable NG snapshot of a standalone OPEN archive without a route, for archives the game
// only reads through its archive record (map archives). Named after the logical leaf.
fs::path archive_snapshot(std::string_view logical_archive, const Bytes& open_archive);
// Caller must serialize publication with consumer reloads and drain asynchronous jobs.
Generation publish(Generation);
Generation current();
}  // namespace sandloader::live_files
