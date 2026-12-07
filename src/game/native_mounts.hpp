#pragma once
#include "sandloader/loader.hpp"

namespace sandloader {
// Captures archive/loose candidates without testing the currently mounted (possibly modded) TOCs.
// Each result corresponds to one input path and is ordered highest priority first.
class NativeMounts {
    std::uint8_t* image_;
    fs::path root_;

public:
    NativeMounts(std::uint8_t* verified_image, fs::path game_root);
    std::vector<std::vector<std::string>> paths(std::span<const std::string> virtual_paths) const;
    // Game-relative path of a registered native archive (its packfile device), e.g. the record
    // collection of a streaming archive. Same device rules as paths().
    std::string archive_path(const void* packfile) const;
};
}  // namespace sandloader
