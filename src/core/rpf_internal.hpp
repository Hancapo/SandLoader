// Internal helpers shared by the RPF reader, override preparation and the patch builders (src/core/rpf*.cpp).
#pragma once
#include "sandloader/rpf.hpp"
#include <stdexcept>

namespace sandloader {
class BuildCache;
class Converter;
namespace rpf_detail {
inline std::uint32_t u32(std::span<const std::uint8_t> b, std::size_t p) {
    return std::uint32_t(b[p]) | std::uint32_t(b[p + 1]) << 8 | std::uint32_t(b[p + 2]) << 16 |
           std::uint32_t(b[p + 3]) << 24;
}
inline std::uint32_t narrow32(std::uint64_t value) {
    if (value > UINT32_MAX) throw std::runtime_error("RPF 32-bit length exceeded");
    return static_cast<std::uint32_t>(value);
}
inline std::uint32_t blocks(std::uint64_t value) {
    if (value % 512 || value / 512 >= 0x7fffff)
        throw std::runtime_error("RPF sector offset reaches the reserved directory marker");
    return static_cast<std::uint32_t>(value / 512);
}
void encode_entry(const Entry& e, Bytes& bytes, std::size_t p);
Bytes encode_toc_impl(const Toc& toc, const Crypto* crypto, bool ignore_aes_failure);

extern thread_local BuildCache* active_build_cache;
extern thread_local Converter* active_converter;
Bytes prepare(const Override& mod, const Entry& original, Entry& candidate, const Crypto& crypto, bool enhanced,
              bool adding = false);
void insert_entry(Toc& toc, std::string_view path, Entry candidate);

ArchivePatch build_archive(const fs::path& root, const std::string& path, const std::vector<const Override*>& mods,
                           std::vector<std::string>& diagnostics, const Crypto& crypto, bool enhanced,
                           const Bytes& original_cache, std::vector<PatchSpan>& cache_blocks,
                           std::vector<PatchSpan>& cache_entries, const Trace& trace, const Trace& progress,
                           std::size_t& processed, std::size_t total);
ArchivePatch build_package_archive(const fs::path& root, const std::string& path,
                                   const std::vector<const Override*>& mods, const Crypto& crypto, bool enhanced,
                                   const Bytes& cache, std::vector<PatchSpan>& cache_blocks, const Trace& trace);
}  // namespace rpf_detail
}  // namespace sandloader
