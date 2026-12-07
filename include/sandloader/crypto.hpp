#pragma once
#include "loader.hpp"
#include <array>
#include <stdexcept>
namespace sandloader {
constexpr std::uint32_t rpf_aes = 0x0ffffff9, rpf_ng = 0x0fefffff;
class AesError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
class Crypto {
public:
    static constexpr std::size_t key_bytes = 101 * 17 * 16, table_bytes = 17 * 16 * 256 * 4;
    static constexpr std::size_t decrypt_bytes = key_bytes + table_bytes;
    static constexpr std::size_t encrypt_bytes = table_bytes + 17 * 16 * 196608;
    Crypto(Bytes aes = {}, Bytes decrypt = {}, Bytes encrypt = {});
    static Crypto load(const fs::path& directory, const Trace& trace = {});
    void transform(std::span<std::uint8_t>, std::uint32_t mode, std::string_view name, std::uint64_t length,
                   bool encrypt) const;
    // SHA-256 over all key material and the filename map; identifies NG output for the persistent build cache.
    std::string material_digest() const;
    // Which material is loaded (AES-only and NG-only material are valid).
    bool has_aes() const { return !aes_.empty(); }
    bool has_ng() const { return !decrypt_.empty(); }

private:
    struct InverseGroup {
        std::uint32_t constant = 0;
        std::array<std::uint32_t, 32> coordinates{};
        std::array<std::array<std::uint8_t, 256>, 4> bytes{};
    };
    void derive_inverse();
    Bytes aes_, decrypt_, encrypt_;
    std::array<std::uint8_t, 256> name_map_{};
    std::vector<InverseGroup> inverse_;
};
}  // namespace sandloader
