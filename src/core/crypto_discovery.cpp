#include "crypto_discovery.hpp"
#include "sandloader/rpf.hpp"
#include <algorithm>
#include <bit>
#include <stdexcept>
#include <zlib.h>

namespace sandloader::crypto_detail {
namespace {
#if SANDLOADER_EMBEDDED_NG_MATERIAL
// Embedded from src/data/ng-material.bin (CMake SANDLOADER_NG_MATERIAL) when the build found it.
const std::uint8_t ng_material[]{
#include "ng_material.inc"
};
#endif

// SHA-1 of exactly one 32-byte block (single padded chunk), used to recognise the game's AES key.
std::array<std::uint8_t, 20> key_fingerprint(std::span<const std::uint8_t, 32> key) {
    std::array<std::uint32_t, 80> words{};
    for (unsigned i = 0; i < 8; ++i)
        words[i] = std::uint32_t(key[i * 4]) << 24 | std::uint32_t(key[i * 4 + 1]) << 16 |
                   std::uint32_t(key[i * 4 + 2]) << 8 | key[i * 4 + 3];
    words[8] = 0x80000000;
    words[15] = 256;
    for (unsigned i = 16; i < 80; ++i)
        words[i] = std::rotl(words[i - 3] ^ words[i - 8] ^ words[i - 14] ^ words[i - 16], 1);
    std::array<std::uint32_t, 5> state{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    auto a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (unsigned i = 0; i < 80; ++i) {
        std::uint32_t f, k;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5a827999;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdc;
        } else {
            f = b ^ c ^ d;
            k = 0xca62c1d6;
        }
        auto next = std::rotl(a, 5) + f + e + k + words[i];
        e = d;
        d = c;
        c = std::rotl(b, 30);
        b = a;
        a = next;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    std::array<std::uint8_t, 20> result{};
    for (unsigned i = 0; i < 5; ++i)
        for (unsigned j = 0; j < 4; ++j) result[i * 4 + j] = static_cast<std::uint8_t>(state[i] >> (24 - j * 8));
    return result;
}

class MaterialRandom {
public:
    explicit MaterialRandom(std::uint32_t seed) {
        auto value = std::bit_cast<std::int32_t>(seed);
        auto magnitude = value == INT32_MIN ? INT32_MAX : value < 0 ? -value : value;
        auto previous = 161803398 - magnitude;
        values_[55] = previous;
        std::int32_t next = 1;
        for (int i = 1; i < 55; ++i) {
            auto slot = (21 * i) % 55;
            values_[slot] = next;
            next = subtract(previous, next);
            if (next < 0) next = add_max(next);
            previous = values_[slot];
        }
        for (int pass = 0; pass < 4; ++pass)
            for (int i = 1; i < 56; ++i) {
                values_[i] = subtract(values_[i], values_[1 + (i + 30) % 55]);
                if (values_[i] < 0) values_[i] = add_max(values_[i]);
            }
    }
    std::uint8_t next() {
        if (++a_ == 56) a_ = 1;
        if (++b_ == 56) b_ = 1;
        auto result = subtract(values_[a_], values_[b_]);
        if (result == INT32_MAX) --result;
        if (result < 0) result = add_max(result);
        values_[a_] = result;
        return static_cast<std::uint8_t>(result);
    }

private:
    static std::int32_t subtract(std::int32_t a, std::int32_t b) {
        return std::bit_cast<std::int32_t>(std::uint32_t(a) - std::uint32_t(b));
    }
    static std::int32_t add_max(std::int32_t a) { return std::bit_cast<std::int32_t>(std::uint32_t(a) + INT32_MAX); }
    std::array<std::int32_t, 56> values_{};
    unsigned a_ = 0, b_ = 21;
};
}  // namespace

std::span<const std::uint8_t> embedded_ng_material() {
#if SANDLOADER_EMBEDDED_NG_MATERIAL
    return ng_material;
#else
    return {};
#endif
}
bool is_game_key(std::span<const std::uint8_t> key) {
    return key.size() == 32 && key_fingerprint(std::span<const std::uint8_t, 32>(key.data(), 32)) == aes_fingerprint;
}

Bytes find_game_key(const fs::path& root, const std::array<std::uint8_t, 20>& fingerprint, const Trace& trace) {
    for (auto filename : {"GTA5.exe", "GTA5_Enhanced.exe"}) {
        try {
            trace.debug("CRYPTO scan executable={} stride=8 candidate_bytes=32", trace_path(root / filename));
            auto key = scan_aes_key(root / filename, fingerprint);
            trace.debug("CRYPTO scan executable={} result={}", filename,
                        key.empty() ? "no fingerprint match" : "matched");
            if (!key.empty()) return key;
        } catch (const std::runtime_error& error) {
            trace("WARN CRYPTO scan executable={} skipped: {}", filename, error.what());
        }
    }
    return {};
}

Bytes scan_aes_key(const fs::path& executable, const std::array<std::uint8_t, 20>& fingerprint) {
    ArchiveFile file(executable);
    constexpr std::uint64_t chunk = 1024 * 1024;
    for (std::uint64_t base = 0; base < file.size(); base += chunk) {
        auto bytes = file.read(base, static_cast<std::size_t>(std::min(chunk + 24, file.size() - base)));
        for (std::size_t i = 0; i < chunk && i + 32 <= bytes.size(); i += 8) {
            if (key_fingerprint(std::span<const std::uint8_t, 32>(bytes.data() + i, 32)) == fingerprint)
                return Bytes(bytes.begin() + i, bytes.begin() + i + 32);
        }
    }
    return {};
}

void material_mask(std::span<std::uint8_t> bytes, const Bytes& aes, bool encode) {
    if (aes.size() != 32) throw std::invalid_argument("material decoder requires a 32-byte AES key");
    std::uint32_t seed = 0;
    for (auto b : aes) {
        seed = (seed + b) * 1025;
        seed ^= seed >> 6;
    }
    seed *= 9;
    seed = (seed ^ (seed >> 11)) * 32769;
    MaterialRandom random(seed);
    for (unsigned pass = 0; pass < 4; ++pass)
        for (auto& b : bytes) {
            auto mask = random.next();
            b = static_cast<std::uint8_t>(encode ? b + mask : b - mask);
        }
}

Bytes decode_ng_material(std::span<const std::uint8_t> encoded, const Bytes& aes) {
    if (encoded.empty() || encoded.size() > 1024 * 1024)
        throw std::runtime_error("NG encoded material size is invalid");
    Bytes compressed(encoded.begin(), encoded.end());
    material_mask(compressed, aes, false);
    Crypto(aes).transform(compressed, rpf_aes, {}, 0, false);
    // Only this prefix is used; the encoded stream may carry additional trailing data.
    constexpr std::size_t retained = Crypto::decrypt_bytes + 256;
    Bytes decoded(1024 * 1024);
    z_stream stream{};
    if (inflateInit2(&stream, -15) != Z_OK) throw std::runtime_error("material inflater initialization failed");
    struct End {
        z_stream* stream;
        ~End() { inflateEnd(stream); }
    } end{&stream};
    stream.next_in = compressed.data();
    stream.avail_in = static_cast<uInt>(compressed.size());
    stream.next_out = decoded.data();
    stream.avail_out = static_cast<uInt>(decoded.size());
    if (inflate(&stream, Z_FINISH) != Z_STREAM_END || stream.total_out < retained)
        throw std::runtime_error("NG material decompression failed or exceeded its size bound");
    decoded.resize(retained);
    return decoded;
}
}  // namespace sandloader::crypto_detail
