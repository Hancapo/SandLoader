#pragma once
#include "rpf.hpp"
namespace sandloader {
std::optional<std::size_t> find_cached_toc(std::span<const std::uint8_t> cache, std::span<const std::uint8_t> prefix);
std::size_t cached_toc_room(std::span<const std::uint8_t> cache, std::size_t header, std::size_t original_size);
void validate_cache_header(std::span<const std::uint8_t> cache);
void restamp_cache(Bytes& cache);
// <module_root>/SandLoader/cache, then %LOCALAPPDATA%/SandLoader/cache (layout.hpp).
std::vector<fs::path> patch_directory_candidates(const fs::path& module_root);
// The first writable patch_directory_candidates entry (created when missing).
fs::path select_patch_directory(const fs::path& module_root);
// normalize()d "<directory>/" of every patch_directory_candidates entry, for in_patch_directory.
std::vector<std::string> patch_directory_keys(const fs::path& module_root);
// True when a hook path key names a file inside one of the keys' directories, whatever its case, slashes or Win32/NT
// prefix (\\?\ or \??\). The loader never reroutes reads of its own generated files (rpf.cache, live sessions).
bool in_patch_directory(std::string_view path_key, std::span<const std::string> keys);
fs::path commit_cache(const fs::path& module_root, const Bytes& cache);
}  // namespace sandloader
