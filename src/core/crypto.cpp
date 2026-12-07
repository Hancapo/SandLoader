#include "sandloader/crypto.hpp"
#include "sandloader/rpf.hpp"
#include "sandloader/file_identity.hpp"
#include "crypto_discovery.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <cstring>
#include <stdexcept>

namespace sandloader {
namespace {
std::uint32_t word(const std::uint8_t* p) {
    std::uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
void put(std::uint8_t* p, std::uint32_t v) { std::memcpy(p, &v, 4); }
constexpr unsigned shuffle[16]{0, 7, 10, 13, 1, 4, 11, 14, 2, 5, 8, 15, 3, 6, 9, 12};
constexpr unsigned source_word[16]{0, 1, 2, 3, 1, 2, 3, 0, 2, 3, 0, 1, 3, 0, 1, 2};
std::uint32_t hash(std::string_view name, const std::array<std::uint8_t, 256>& map) {
    std::uint32_t h = 0;
    for (unsigned char c : name) {
        h = (h + map[c]) * 1025;
        h ^= h >> 6;
    }
    h *= 9;
    return (h ^ (h >> 11)) * 32769;
}
void aes(std::span<std::uint8_t> data, const Bytes& key, bool encrypt) {
    struct Handles {
        BCRYPT_ALG_HANDLE algorithm{};
        BCRYPT_KEY_HANDLE key{};
        ~Handles() {
            if (key) BCryptDestroyKey(key);
            if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
        }
    } handles;
    auto check = [](NTSTATUS status) {
        if (status < 0) throw AesError("Windows AES transform failed");
    };
    if (BCryptOpenAlgorithmProvider(&handles.algorithm, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0)
        throw AesError("Windows AES provider initialization failed");
    // The chaining-mode status is deliberately unchecked; the transform result decides success.
    BCryptSetProperty(handles.algorithm, BCRYPT_CHAINING_MODE,
                      reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_ECB)),
                      sizeof(BCRYPT_CHAIN_MODE_ECB), 0);
    if (BCryptGenerateSymmetricKey(handles.algorithm, &handles.key, nullptr, 0, const_cast<PUCHAR>(key.data()), 32,
                                   0) != 0)
        throw AesError("Windows AES key initialization failed");
    auto size = data.size() & ~std::size_t(15);
    if (size > ULONG_MAX) throw std::runtime_error("AES buffer too large");
    // CNG may write into the output buffer even when it reports failure, so transform a copy.
    Bytes input(data.begin(), data.begin() + size);
    ULONG written = 0;
    auto operation = encrypt ? BCryptEncrypt : BCryptDecrypt;
    check(operation(handles.key, input.data(), static_cast<ULONG>(size), nullptr, nullptr, 0, data.data(),
                    static_cast<ULONG>(size), &written, 0));
    if (written != size) throw AesError("AES output length mismatch");
}
}  // namespace
Crypto::Crypto(Bytes aes, Bytes decrypt, Bytes encrypt)
    : aes_(std::move(aes)), decrypt_(std::move(decrypt)), encrypt_(std::move(encrypt)) {
    if ((!aes_.empty() && aes_.size() != 32) || (!decrypt_.empty() && decrypt_.size() != decrypt_bytes) ||
        (!encrypt_.empty() && (encrypt_.size() != encrypt_bytes || decrypt_.empty())))
        throw std::invalid_argument("invalid AES/NG material size or missing NG decryption data");
    for (unsigned i = 0; i < 256; ++i)
        name_map_[i] = static_cast<std::uint8_t>(i >= 'A' && i <= 'Z' ? i + 32 : i == '\\' ? '/' : i);
    if (!decrypt_.empty() && encrypt_.empty()) derive_inverse();
}
Crypto Crypto::load(const fs::path& directory, const Trace& trace) {
    trace.debug("CRYPTO begin overrides={}", trace_path(directory));
    auto read = [&](const char* name, std::size_t expected) {
        auto path = directory / name;
        if (!fs::exists(path)) return Bytes{};
        ArchiveFile file(path);
        if (file.size() != expected) throw std::runtime_error("invalid crypto material length: " + path.string());
        trace.debug("CRYPTO explicit material={} bytes={}", name, expected);
        return file.read(0, expected);
    };
    auto aes = read("aes.bin", 32), decrypt = read("ng-decrypt.bin", decrypt_bytes),
         encrypt = read("ng-encrypt.bin", encrypt_bytes);
    if (aes.empty()) aes = crypto_detail::find_game_key(directory.parent_path(), crypto_detail::aes_fingerprint, trace);
    if (aes.empty() && decrypt.empty())
        throw std::runtime_error("crypto material unavailable; no game key or SandLoader.keys override found");
    Bytes decoded;
    if (decrypt.empty() && crypto_detail::is_game_key(aes) && !crypto_detail::embedded_ng_material().empty()) {
        trace.debug("CRYPTO decoding embedded NG material");
        decoded = crypto_detail::decode_ng_material(crypto_detail::embedded_ng_material(), aes);
        decrypt.assign(decoded.begin(), decoded.begin() + decrypt_bytes);
    }
    trace.debug("CRYPTO initializing AES={} NG={} inverse={}", !aes.empty(), !decrypt.empty(),
                decrypt.empty()   ? "unavailable"
                : encrypt.empty() ? "derive in memory"
                                  : "explicit tables");
    Crypto result(std::move(aes), std::move(decrypt), std::move(encrypt));
    if (!decoded.empty()) std::copy(decoded.begin() + decrypt_bytes, decoded.end(), result.name_map_.begin());
    trace("CRYPTO ready filename_map={}", decoded.empty() ? "default" : "embedded");
    return result;
}

std::string Crypto::material_digest() const {
    Sha256 hash;
    for (std::span<const std::uint8_t> part :
         {std::span<const std::uint8_t>(aes_), std::span<const std::uint8_t>(decrypt_),
          std::span<const std::uint8_t>(encrypt_), std::span<const std::uint8_t>(name_map_)}) {
        std::uint8_t size[8];
        for (unsigned i = 0; i < 8; ++i) size[i] = static_cast<std::uint8_t>(std::uint64_t(part.size()) >> (8 * i));
        hash.add(size);
        hash.add(part);
    }
    return hash.finish();
}

void Crypto::derive_inverse() {
    std::vector<InverseGroup> inverse(17 * 4);
    for (unsigned r = 0; r < 17; ++r)
        for (unsigned w = 0; w < 4; ++w) {
            auto& group = inverse[r * 4 + w];
            std::array<std::array<std::uint32_t, 256>, 4> tables{};
            std::array<std::uint32_t, 32> columns{}, basis{}, coefficients{};
            for (unsigned slot = 0; slot < 4; ++slot) {
                auto index = (r >= 2 && r <= 15) ? shuffle[w * 4 + slot] : w * 4 + slot;
                for (unsigned b = 0; b < 256; ++b)
                    tables[slot][b] = word(decrypt_.data() + key_bytes + ((r * 16 + index) * 256 + b) * 4);
                group.constant ^= tables[slot][0];
                std::array<std::uint32_t, 32> local{};
                unsigned rank = 0;
                for (auto value : tables[slot]) {
                    value ^= tables[slot][0];
                    for (int bit = 31; bit >= 0; --bit)
                        if (value & (1u << bit)) {
                            if (local[bit])
                                value ^= local[bit];
                            else {
                                local[bit] = value;
                                ++rank;
                                break;
                            }
                        }
                }
                if (rank != 8) throw std::runtime_error("NG table is not an invertible 8-bit affine image");
                unsigned column = slot * 8;
                for (int bit = 31; bit >= 0; --bit)
                    if (local[bit]) columns[column++] = local[bit];
            }
            for (unsigned column = 0; column < 32; ++column) {
                auto value = columns[column], coefficient = 1u << column;
                for (int bit = 31; bit >= 0; --bit)
                    if (value & (1u << bit)) {
                        if (basis[bit]) {
                            value ^= basis[bit];
                            coefficient ^= coefficients[bit];
                        } else {
                            basis[bit] = value;
                            coefficients[bit] = coefficient;
                            break;
                        }
                    }
                if (!value) throw std::runtime_error("NG round has dependent table images");
            }
            auto coordinates = [&](std::uint32_t value) {
                std::uint32_t result = 0;
                for (int bit = 31; bit >= 0; --bit)
                    if (value & (1u << bit)) {
                        value ^= basis[bit];
                        result ^= coefficients[bit];
                    }
                return result;
            };
            for (unsigned bit = 0; bit < 32; ++bit) group.coordinates[bit] = coordinates(1u << bit);
            for (unsigned slot = 0; slot < 4; ++slot) {
                std::array<bool, 256> seen{};
                for (unsigned b = 0; b < 256; ++b) {
                    auto value = coordinates(tables[slot][b] ^ tables[slot][0]);
                    if (value & ~(255u << (slot * 8)))
                        throw std::runtime_error("NG table image failed inverse validation");
                    auto index = value >> (slot * 8);
                    if (seen[index]) throw std::runtime_error("NG table contains duplicate output words");
                    seen[index] = true;
                    group.bytes[slot][index] = static_cast<std::uint8_t>(b);
                }
            }
        }
    inverse_ = std::move(inverse);
}
void Crypto::transform(std::span<std::uint8_t> data, std::uint32_t mode, std::string_view name, std::uint64_t length,
                       bool encrypt) const {
    if (!mode || mode == rpf_open) return;
    if (mode == rpf_aes) {
        if (data.size() < 16) return;
        if (aes_.empty()) throw AesError("AES key not found in game executables or SandLoader.keys/aes.bin");
        aes(data, aes_, encrypt);
        return;
    }
    if (mode != rpf_ng) throw std::runtime_error("unsupported RPF encryption mode");
    if (decrypt_.empty() || (encrypt && encrypt_.empty() && inverse_.empty()))
        throw std::runtime_error("NG material unavailable; automatic discovery needs a matching game AES key");
    auto key = decrypt_.data() + ((hash(name, name_map_) + static_cast<std::uint32_t>(length) + 61u) % 101) * 17 * 16;
    auto table = [&](unsigned round, unsigned index, unsigned byte, bool inverse) {
        return word((inverse ? encrypt_.data() : decrypt_.data() + key_bytes) +
                    ((round * 16 + index) * 256 + byte) * 4);
    };
    for (std::size_t offset = 0; offset + 16 <= data.size(); offset += 16) {
        auto block = data.data() + offset;
        auto round = [&](unsigned r) {
            const bool shuffled = r >= 2 && r <= 15;
            std::uint8_t input[16], output[16]{};
            std::memcpy(input, block, 16);
            if (encrypt)
                for (unsigned w = 0; w < 4; ++w) put(input + 4 * w, word(input + 4 * w) ^ word(key + r * 16 + w * 4));
            if (encrypt && !inverse_.empty()) {
                for (unsigned w = 0; w < 4; ++w) {
                    const auto& group = inverse_[r * 4 + w];
                    auto value = word(input + w * 4) ^ group.constant;
                    std::uint32_t coordinates = 0;
                    for (unsigned bit = 0; bit < 32; ++bit)
                        if (value & (1u << bit)) coordinates ^= group.coordinates[bit];
                    for (unsigned slot = 0; slot < 4; ++slot) {
                        auto index = shuffled ? shuffle[w * 4 + slot] : w * 4 + slot;
                        output[index] = group.bytes[slot][(coordinates >> (slot * 8)) & 255];
                    }
                }
            } else if (encrypt && shuffled) {
                for (unsigned i = 0; i < 16; ++i) {
                    auto value = word(input + source_word[i] * 4);
                    auto lut = encrypt_.data() + table_bytes + (r * 16 + i) * 196608;
                    auto first = lut[131072 + (value >> 16)];
                    auto second = lut[65536 + unsigned(first) * 256 + ((value >> 8) & 255)];
                    output[i] = lut[unsigned(second) * 256 + (value & 255)];
                }
            } else {
                for (unsigned w = 0; w < 4; ++w) {
                    std::uint32_t value = encrypt ? 0 : word(key + r * 16 + w * 4);
                    for (unsigned i = 0; i < 4; ++i) {
                        auto index = shuffled ? shuffle[w * 4 + i] : w * 4 + i;
                        value ^= table(r, index, input[index], encrypt);
                    }
                    put(output + 4 * w, value);
                }
            }
            std::memcpy(block, output, 16);
        };
        if (encrypt)
            for (int r = 16; r >= 0; --r) round(static_cast<unsigned>(r));
        else
            for (unsigned r = 0; r < 17; ++r) round(r);
    }
}
}  // namespace sandloader
