// Deterministic stand-in for SandLoaderConvert.dll with the same C ABI (include/sandloader/sl_convert.h), so the loader
// integration is tested without .NET. Built twice: sandloader_fake_convert (ABI 1) and sandloader_fake_convert_abi
// (FAKE_CONVERT_ABI=99, whose sl_convert must never be called).
// Conversion: the RSC7 version becomes the target's version for the kind, the page flags stay, every body byte is
// XORed with 0x20 and "+fake" is appended. Markers in the body: FAIL -> error, CRASH -> access violation,
// OVERSIZE -> output beyond the loader's 16 MiB limit. A YCD/YBN/YMAP/YTYP/YNV/YND (same version in both editions)
// whose body starts with 'E' is "already Enhanced"; YPT is always unchanged, as with the real bridge.
#define SL_CONVERT_API __declspec(dllexport)
#include "sandloader/sl_convert.h"
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string_view>

#ifndef FAKE_CONVERT_ABI
#define FAKE_CONVERT_ABI SL_CONVERT_ABI
#endif

namespace {
std::atomic<int> calls{0};
std::uint32_t version_for(std::uint32_t kind, std::uint32_t target) {
    const bool enhanced = target == SL_CONVERT_ENHANCED;
    switch (kind) {
    case SL_CONVERT_YTD: return enhanced ? 5 : 13;
    case SL_CONVERT_YDR:
    case SL_CONVERT_YDD: return enhanced ? 159 : 165;
    case SL_CONVERT_YFT: return enhanced ? 171 : 162;
    case SL_CONVERT_YCD: return 46;
    case SL_CONVERT_YBN: return 43;
    case SL_CONVERT_YMAP:
    case SL_CONVERT_YTYP:
    case SL_CONVERT_YNV: return 2;
    case SL_CONVERT_YND: return 1;
    default: return 0;
    }
}
bool shared(std::uint32_t kind) { return kind == SL_CONVERT_YCD || (kind >= SL_CONVERT_YBN && kind <= SL_CONVERT_YND); }
std::int32_t report(char* error, std::uint32_t capacity, std::int32_t status, std::string_view text) {
    if (error && capacity) {
        auto length = text.size() < capacity - 1 ? text.size() : capacity - 1;
        std::memcpy(error, text.data(), length);
        error[length] = 0;
    }
    return status;
}
}  // namespace

extern "C" {
__declspec(dllexport) int __cdecl fake_convert_calls(void) { return calls.load(); }

SL_CONVERT_API std::uint32_t __cdecl sl_convert_abi(void) { return FAKE_CONVERT_ABI; }

SL_CONVERT_API std::int32_t __cdecl sl_convert(std::uint32_t kind, std::uint32_t target, const std::uint8_t* data,
                                               std::uint64_t size, std::uint8_t** out, std::uint64_t* out_size,
                                               char* error, std::uint32_t error_capacity) {
    if constexpr (FAKE_CONVERT_ABI != SL_CONVERT_ABI)
        std::abort();  // a mismatched bridge must be rejected before any call
    ++calls;
    *out = nullptr;
    *out_size = 0;
    if (!data || size < 16 || std::memcmp(data, "RSC7", 4))
        return report(error, error_capacity, SL_CONVERT_ERROR, "fake: not an RSC7 file");
    std::string_view body(reinterpret_cast<const char*>(data) + 16, static_cast<std::size_t>(size - 16));
    if (body.find("FAIL") != std::string_view::npos)
        return report(error, error_capacity, SL_CONVERT_ERROR, "fake failure requested by the fixture");
    if (body.find("CRASH") != std::string_view::npos) {
        volatile int* null = nullptr;
        *null = 1;
    }
    if (kind == SL_CONVERT_YPT)
        return report(error, error_capacity, SL_CONVERT_UNCHANGED, "fake: YPT is not supported");
    auto version = version_for(kind, target);
    if (!version) return report(error, error_capacity, SL_CONVERT_ERROR, "fake: unknown kind");
    std::uint32_t current;
    std::memcpy(&current, data + 4, 4);
    if ((shared(kind) && !body.empty() && body[0] == 'E') || (!shared(kind) && current == version))
        return report(error, error_capacity, SL_CONVERT_UNCHANGED, "fake: already the target edition");
    std::uint64_t length = body.find("OVERSIZE") != std::string_view::npos ? 0x1000000 : size + 5;
    auto* bytes = static_cast<std::uint8_t*>(std::malloc(static_cast<std::size_t>(length)));
    if (!bytes) return report(error, error_capacity, SL_CONVERT_ERROR, "fake: out of memory");
    std::memset(bytes, 0, static_cast<std::size_t>(length));
    std::memcpy(bytes, data, 16);
    std::memcpy(bytes + 4, &version, 4);
    for (std::uint64_t i = 16; i < size && i < length; ++i) bytes[i] = data[i] ^ 0x20;
    if (length == size + 5) std::memcpy(bytes + size, "+fake", 5);
    *out = bytes;
    *out_size = length;
    return SL_CONVERT_CONVERTED;
}

SL_CONVERT_API void __cdecl sl_convert_free(std::uint8_t* p) { std::free(p); }
}
