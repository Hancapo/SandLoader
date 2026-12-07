#pragma once
// Synthetic .ybn resources (RSC7, one system page) in the layout the static bounds store reads and map_data::read_bounds
// decodes: root bound at 0x50000000 (type byte +0x10, corners +0x20/+0x30), composite children pointer +0x70, per-child
// type/include flags +0x90, child count +0xA2; children are 0x70-byte bounds with their own corners.
#include "sandloader/rpf.hpp"
#include <array>
#include <cstring>
#include <vector>

namespace ybn_fixtures {
using sandloader::Bytes;
struct Child {
    std::array<float, 6> box{-1, -1, -1, 1, 1, 1};
    std::uint32_t type_flags = 0;
    bool null = false;
};
struct Collision {
    std::uint32_t version = 43;
    std::uint8_t type = 10;                          // 10 composite, 3 box
    std::uint32_t word = 0x406B1940;                 // Enhanced composite file vtable word (Legacy 0x4062BAA8)
    std::array<float, 6> root{-1, -1, -1, 1, 1, 1};  // root box (a composite's own box is not what the game streams by)
    std::vector<Child> children{Child{}};
    bool flags = true;  // write the per-child flags array
};
template <class T>
void put(Bytes& b, std::size_t at, T v) {
    if (b.size() < at + sizeof(T)) b.resize(at + sizeof(T));
    std::memcpy(b.data() + at, &v, sizeof(T));
}
inline void corners(Bytes& b, std::size_t at, const std::array<float, 6>& box) {
    // FiveFury order: maximum at +0x20, minimum at +0x30 (the game unions both corners).
    for (int i = 0; i < 3; ++i) {
        put<float>(b, at + 0x20 + 4 * i, box[3 + i]);
        put<float>(b, at + 0x30 + 4 * i, box[i]);
    }
}
inline Bytes ybn(const Collision& c) {
    constexpr std::uint64_t base = 0x50000000;
    Bytes s(0x100);
    put<std::uint32_t>(s, 0, c.word);
    s[0x10] = c.type;
    corners(s, 0, c.root);
    if (c.type == 10) {
        std::size_t children = 0x100, flags = children + 8 * c.children.size(), first = flags + 8 * c.children.size();
        first = (first + 15) & ~std::size_t(15);
        put<std::uint64_t>(s, 0x70, base + children);
        put<std::uint64_t>(s, 0x90, c.flags ? base + flags : 0);
        put<std::uint16_t>(s, 0xa0, static_cast<std::uint16_t>(c.children.size()));
        put<std::uint16_t>(s, 0xa2, static_cast<std::uint16_t>(c.children.size()));
        for (std::size_t i = 0; i < c.children.size(); ++i) {
            auto at = first + 0x70 * i;
            put<std::uint64_t>(s, children + 8 * i, c.children[i].null ? 0 : base + at);
            if (c.flags) {
                put<std::uint32_t>(s, flags + 8 * i, c.children[i].type_flags);
                put<std::uint32_t>(s, flags + 8 * i + 4, 0);
            }
            put<std::uint32_t>(s, at, 0x406B1F48);
            s.resize(std::max(s.size(), at + 0x70));
            s[at + 0x10] = 3;
            corners(s, at, c.children[i].box);
        }
    }
    unsigned shift = 0;
    while ((std::size_t(0x200) << shift) < s.size()) ++shift;
    s.resize(std::size_t(0x200) << shift);
    auto payload = sandloader::deflate_raw(s);
    Bytes resource(16);
    put<std::uint32_t>(resource, 0, 0x37435352);
    put<std::uint32_t>(resource, 4, c.version);
    put<std::uint32_t>(resource, 8, (1u << 27) | shift);
    put<std::uint32_t>(resource, 12, 0);
    resource.insert(resource.end(), payload.begin(), payload.end());
    return resource;
}
}  // namespace ybn_fixtures
