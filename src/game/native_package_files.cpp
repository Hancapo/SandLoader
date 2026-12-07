#include "native_package_files.hpp"
#include <algorithm>

namespace sandloader {
NativePackageFiles::NativePackageFiles(PackageReader& current, PackageReader& next, Paths paths)
    : current_(current), next_(next), paths_(std::move(paths)) {
    if (!paths_) throw std::runtime_error("package file capture requires native mount resolution");
}
void NativePackageFiles::capture(std::span<const std::string> inputs) {
    std::vector<std::string> pending;
    for (const auto& input : inputs) {
        auto path = live_files::route_path(input);
        if (!snapshots_.contains(path) && std::find(pending.begin(), pending.end(), path) == pending.end())
            pending.push_back(std::move(path));
    }
    if (pending.empty()) return;
    auto candidates = paths_(pending);
    if (candidates.size() != pending.size()) throw std::runtime_error("native mount result count changed");
    std::map<std::string, Snapshot> staged;
    for (std::size_t i = 0; i < pending.size(); ++i) {
        if (candidates[i].empty()) throw std::runtime_error("no native mounts for " + pending[i]);
        Snapshot snapshot;
        snapshot.winners[0] = current_.read_first(candidates[i]);
        snapshot.winners[1] = next_.read_first(candidates[i]);
        snapshot.candidates = std::move(candidates[i]);
        staged.emplace(pending[i], std::move(snapshot));
    }
    snapshots_.merge(staged);
}
Bytes NativePackageFiles::read(std::string_view input, bool next) {
    auto path = live_files::route_path(input);
    const std::array paths{path};
    capture(paths);
    const auto& winner = snapshots_.at(path).winners[next];
    if (!winner)
        throw std::runtime_error("required settings file is absent in the " + std::string(next ? "next" : "current") +
                                 " generation: " + path);
    return winner->bytes;
}
std::vector<live_files::File> NativePackageFiles::files(bool next) const {
    std::vector<live_files::File> result;
    result.reserve(snapshots_.size());
    for (const auto& [path, snapshot] : snapshots_) {
        const auto& winner = snapshot.winners[next];
        result.push_back({path, winner ? std::optional<Bytes>(winner->bytes) : std::nullopt});
    }
    return result;
}
void NativePackageFiles::verify_mounts() const {
    if (snapshots_.empty()) return;
    std::vector<std::string> paths;
    paths.reserve(snapshots_.size());
    for (const auto& [path, snapshot] : snapshots_) paths.push_back(path);
    auto candidates = paths_(paths);
    if (candidates.size() != paths.size()) throw std::runtime_error("native mount result count changed");
    for (std::size_t i = 0; i < paths.size(); ++i)
        if (candidates[i] != snapshots_.at(paths[i]).candidates)
            throw std::runtime_error("native mount order changed during package transaction: " + paths[i]);
}
bool NativePackageFiles::covers(std::string_view archive_path) const {
    auto path = normalize_hook_path(archive_path);
    for (const auto& [logical, snapshot] : snapshots_)
        for (const auto& candidate : snapshot.candidates) {
            if (path == candidate) return true;
            if (logical == "platform:/levels/gta5/cloudhats/v_clouds.rpf" && path.starts_with(candidate + "/"))
                return true;
        }
    return false;
}
bool NativePackageFiles::covers(std::string_view archive_path, std::string_view logical) const {
    auto found = snapshots_.find(live_files::route_path(logical));
    if (found == snapshots_.end()) return false;
    const auto& candidates = found->second.candidates;
    return std::find(candidates.begin(), candidates.end(), normalize_hook_path(archive_path)) != candidates.end();
}
}  // namespace sandloader
