#include "sandloader/cache.hpp"
#include "sandloader/layout.hpp"
#include "sandloader/loader.hpp"
#include <windows.h>
#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>

namespace sandloader {
std::optional<std::size_t> find_cached_toc(std::span<const std::uint8_t> cache, std::span<const std::uint8_t> prefix) {
    if (prefix.size() != 64) throw std::invalid_argument("cache TOC signature must contain 64 bytes");
    auto it = std::search(cache.begin(), cache.end(), prefix.begin(), prefix.end());
    if (it == cache.end() || it - cache.begin() < 16) return std::nullopt;
    return static_cast<std::size_t>(it - cache.begin() - 16);
}
std::size_t cached_toc_room(std::span<const std::uint8_t> cache, std::size_t header, std::size_t original_size) {
    if (header > cache.size()) throw std::runtime_error("cached TOC outside cache");
    if (original_size > cache.size() - header) return cache.size() - header;
    for (auto i = header + original_size; i + 4 <= cache.size(); i += 4) {
        std::uint32_t magic;
        memcpy(&magic, cache.data() + i, 4);
        if (magic == rpf_magic) return i - header;
    }
    return cache.size() - header;
}
void validate_cache_header(std::span<const std::uint8_t> cache) {
    // The restamp hash runs a long-buffer loop; caches of 64 bytes or less are not a valid input.
    if (cache.size() <= 64) throw std::runtime_error("rpf.cache is too short for integrity restamping");
    std::uint32_t magic;
    memcpy(&magic, cache.data(), 4);
    if (magic != 0x52485348) throw std::runtime_error("rpf.cache missing HSHR header");
}
void restamp_cache(Bytes& cache) {
    validate_cache_header(cache);
    auto read = [&](std::size_t offset) {
        std::uint64_t value;
        memcpy(&value, cache.data() + offset, 8);
        return value;
    };
    std::uint32_t count;
    memcpy(&count, cache.data() + 16, 4);
    constexpr std::uint64_t multiplier = 0x9ddfea08eb382d69, k = 0xb492b66fbe98f273;
    auto shift = [](std::uint64_t v) { return v ^ (v >> 47); };
    auto h16 = [&](std::uint64_t a, std::uint64_t b) {
        auto x = shift((a ^ b) * multiplier);
        return shift((b ^ x) * multiplier) * multiplier;
    };
    auto seed = (std::uint64_t(((count << 8) + 16776704u) | (((count & 65535) << 16) + 16711680u) | (count + 16777213u))
                 << 40) |
                (std::uint64_t(count - 4) << 32) | (std::uint64_t(count - 5) << 24) | (std::uint64_t(count - 6) << 16) |
                (std::uint64_t(count - 7) << 8);
    memcpy(cache.data() + 8, &seed, 8);
    auto length = cache.size();
    auto t40 = read(length - 40), t16 = read(length - 16), t56 = read(length - 56), t48 = read(length - 48),
         t24 = read(length - 24);
    auto y = t56 + t16, z = h16(length + t48, t24), t64 = length + read(length - 64);
    auto vfirst = t64 + t56 + t48 + t40;
    auto vsecond = std::rotl(z + t64 + t40, 43) + t64 + std::rotl(t64 + t56 + t48, 20);
    auto wbase = t56 + t16 + read(length - 32) + k, wsum = wbase + t16 + t24;
    auto wfirst = read(length - 8) + wsum;
    auto wsecond = std::rotl(wbase + t40 + read(length - 8), 43) + wbase + std::rotl(wsum, 20);
    auto x = read(0) + k * t40;
    for (std::size_t i = 0; i < ((length - 1) & ~std::size_t(63)); i += 64) {
        auto old_z = z, q8 = read(i + 8), q16 = read(i + 16), q48 = read(i + 48), q40 = read(i + 40),
             q24 = read(i + 24), q56 = read(i + 56);
        z = wsecond ^ (k * std::rotl(q8 + vfirst + y + x, 27));
        y = k * std::rotl(q48 + vsecond + y, 22) + q40 + vfirst;
        auto vbase = read(i) + k * vsecond;
        x = k * std::rotl(wfirst + old_z, 31);
        auto vsum = vbase + q16 + q8, next_wbase = read(i + 32) + x + wsecond;
        vsecond = std::rotl(z + vbase + q24 + wfirst, 43) + std::rotl(vsum, 20) + vbase;
        vfirst = q24 + vsum;
        auto next_wsum = next_wbase + q48 + q40;
        wfirst = q56 + next_wsum;
        wsecond = std::rotl(q56 + next_wbase + y + q16, 43) + std::rotl(next_wsum, 20) + next_wbase;
    }
    auto inner = h16(h16(vfirst, wfirst) + z + k * shift(y), x + h16(vsecond, wsecond));
    auto result = h16(inner + 0x651e95c4d06fbfb1, seed);
    memcpy(cache.data() + 8, &result, 8);
}
std::vector<fs::path> patch_directory_candidates(const fs::path& module_root) {
    std::vector<fs::path> directories{layout::cache(module_root)};
    wchar_t local[32768]{};
    auto count = GetEnvironmentVariableW(L"LOCALAPPDATA", local, 32768);
    if (count && count < 32768) directories.push_back(layout::cache(fs::path(local)));
    return directories;
}
fs::path select_patch_directory(const fs::path& module_root) {
    for (const auto& directory : patch_directory_candidates(module_root)) {
        std::error_code error;
        fs::create_directories(directory, error);
        if (error) continue;
        auto probe_path = directory / ".w";
        std::ofstream probe(probe_path, std::ios::out | std::ios::trunc);
        if (!probe) continue;
        probe.close();
        fs::remove(probe_path, error);
        return directory;
    }
    throw std::runtime_error("no writable patch directory");
}
std::vector<std::string> patch_directory_keys(const fs::path& module_root) {
    std::vector<std::string> keys;
    for (const auto& directory : patch_directory_candidates(module_root)) {
        std::error_code error;
        auto absolute = fs::absolute(directory, error);
        // The same UTF-8 bytes path_key() produces for a hooked path, then normalize()d.
        auto key = normalize(trace_path(error ? directory : absolute));
        if (!key.empty()) keys.push_back(key + "/");
    }
    return keys;
}
bool in_patch_directory(std::string_view path_key, std::span<const std::string> keys) {
    auto path = normalize(path_key);
    for (const auto& key : keys)
        for (auto at = path.find(key); at != std::string::npos; at = path.find(key, at + 1))
            if (at == 0 || path[at - 1] == '/') return true;
    return false;
}
fs::path commit_cache(const fs::path& module_root, const Bytes& cache) {
    // Once the probe selects a directory, cache failures do not select another.
    auto directory = select_patch_directory(module_root);
    auto temp = directory / "rpf.cache.new", target = directory / "rpf.cache";
    std::ofstream output(temp, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("patched rpf.cache temporary file open failed");
    output.write(reinterpret_cast<const char*>(cache.data()), static_cast<std::streamsize>(cache.size()));
    output.close();
    bool verified = false;
    try {
        ArchiveFile verify(temp);
        verified = output.good() && verify.size() == cache.size();
    } catch (...) {}
    if (verified && MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return target;
    std::error_code error;
    fs::remove(temp, error);
    throw std::runtime_error("patched rpf.cache write/verify/commit failed");
}
}  // namespace sandloader
