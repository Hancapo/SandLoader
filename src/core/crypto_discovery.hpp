#pragma once
#include "sandloader/crypto.hpp"

namespace sandloader::crypto_detail {
inline constexpr std::array<std::uint8_t, 20> aes_fingerprint{0xa0, 0x79, 0x61, 0x28, 0xa7, 0x75, 0x72,
                                                              0x0a, 0xc2, 0x04, 0xd9, 0x81, 0x9f, 0x68,
                                                              0xc1, 0x72, 0xe3, 0x95, 0x2c, 0x6d};
Bytes scan_aes_key(const fs::path& executable, const std::array<std::uint8_t, 20>& fingerprint = aes_fingerprint);
Bytes find_game_key(const fs::path& root, const std::array<std::uint8_t, 20>& fingerprint = aes_fingerprint,
                    const Trace& trace = {});
bool is_game_key(std::span<const std::uint8_t> key);
Bytes decode_ng_material(std::span<const std::uint8_t> encoded, const Bytes& aes);
std::span<const std::uint8_t> embedded_ng_material();
// Knuth's subtractive PRNG; exposed here for an independent .NET test fixture.
void material_mask(std::span<std::uint8_t> bytes, const Bytes& aes, bool encode);
}  // namespace sandloader::crypto_detail
