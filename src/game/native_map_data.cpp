#include "native_map_data.hpp"
#include "core/native_ui.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <stdexcept>

namespace sandloader {
namespace {
// fwAssetStore pool: +64 data, +72 per-slot flags (bit7 = free), +80 capacity, +84 stride.
std::uint8_t* map_definition(std::uint8_t* store, unsigned local) {
    auto data = *reinterpret_cast<std::uint8_t**>(store + 64);
    auto valid = *reinterpret_cast<std::uint8_t**>(store + 72);
    auto capacity = *reinterpret_cast<unsigned*>(store + 80);
    auto stride = *reinterpret_cast<unsigned*>(store + 84);
    if (!data || !valid || capacity > 0x10000 || stride < 40 || stride > 4096)
        throw std::runtime_error("map data store is not initialized");
    if (local >= capacity || (valid[local] & 0x80)) return nullptr;
    return data + std::size_t(local) * stride;
}
unsigned map_capacity(std::uint8_t* store) { return *reinterpret_cast<unsigned*>(store + 80); }
map_data::Box extents(std::uint8_t* store, std::size_t offset, unsigned local) {
    auto table = *reinterpret_cast<const float**>(store + offset);
    if (!table) throw std::runtime_error("map data extents are not initialized");
    map_data::Box box;
    std::memcpy(box.min.data(), table + 8ull * local, 12);
    std::memcpy(box.max.data(), table + 8ull * local + 4, 12);
    return box;
}
// IPL swap table (ApplyIplSet 0x936610): 21 records of 28 bytes from store+512: active byte, then
// the two swapped slots at +8/+12.
bool map_swapped(std::uint8_t* store, unsigned local) {
    for (unsigned i = 0; i < 21; ++i) {
        auto record = store + 512 + 28ull * i;
        if (record[0] &&
            (*reinterpret_cast<unsigned*>(record + 8) == local || *reinterpret_cast<unsigned*>(record + 12) == local))
            return true;
    }
    return false;
}
// Definition layout (InitFromData 0x928F70, cache restore 0x9369A0): +12 name hash, +16 parent def,
// +32 flags, +36 content flags; store+232 entity extents, store+464 streaming extents (32 B/slot).
map_data::Definition read_definition(std::uint8_t* store, unsigned local) {
    auto def = map_definition(store, local);
    if (!def) throw std::runtime_error("map data slot is not registered");
    map_data::Definition result;
    result.flags = *reinterpret_cast<std::uint32_t*>(def + 32);
    result.content_flags = *reinterpret_cast<std::uint16_t*>(def + 36);
    if (auto parent = *reinterpret_cast<std::uint8_t**>(def + 16))
        result.parent = *reinterpret_cast<std::uint32_t*>(parent + 12);
    result.entities = extents(store, 232, local);
    result.streaming = extents(store, 464, local);
    result.swapped = map_swapped(store, local);
    return result;
}
std::vector<unsigned> map_descendants(std::uint8_t* store, unsigned local) {
    std::vector<std::uint8_t*> parents{map_definition(store, local)};
    if (!parents.front()) throw std::runtime_error("map data slot is not registered");
    std::vector<unsigned> result;
    // Parent depth is at most three (def bits 17-18); bound the walk regardless.
    for (unsigned level = 0; level < 4 && !parents.empty(); ++level) {
        std::vector<std::uint8_t*> next;
        for (unsigned i = 0; i < map_capacity(store); ++i) {
            auto def = map_definition(store, i);
            if (!def) continue;
            auto parent = *reinterpret_cast<std::uint8_t**>(def + 16);
            if (parent && std::find(parents.begin(), parents.end(), parent) != parents.end()) {
                result.push_back(i);
                next.push_back(def);
            }
        }
        parents = std::move(next);
    }
    if (!parents.empty()) throw std::runtime_error("map data hierarchy is deeper than the game supports");
    return result;
}
unsigned map_depth(std::uint8_t* store, unsigned local) {
    auto def = map_definition(store, local);
    if (!def) throw std::runtime_error("map data slot is not registered");
    unsigned depth = 0;
    for (auto parent = *reinterpret_cast<std::uint8_t**>(def + 16); parent;
         parent = *reinterpret_cast<std::uint8_t**>(parent + 16))
        if (++depth > 4) throw std::runtime_error("map data parent chain is cyclic");
    return depth;
}
std::vector<unsigned> map_type_dependencies(std::uint8_t* store, unsigned local) {
    auto def = map_definition(store, local);
    if (!def) throw std::runtime_error("map data slot is not registered");
    auto count = *reinterpret_cast<std::uint32_t*>(def + 36) >> 16;
    if (count > 6) throw std::runtime_error("map data def has more than six type dependencies");
    if (count <= 1)
        return count ? std::vector<unsigned>{*reinterpret_cast<std::uint32_t*>(def + 24)} : std::vector<unsigned>{};
    auto list = *reinterpret_cast<std::uint32_t**>(def + 24);
    if (!list) throw std::runtime_error("map data def lost its type dependency list");
    return {list, list + count};
}
std::vector<unsigned> map_type_dependants(std::uint8_t* store, unsigned type_slot) {
    std::vector<unsigned> result;
    for (unsigned i = 0; i < map_capacity(store); ++i) {
        if (!map_definition(store, i)) continue;
        auto deps = map_type_dependencies(store, i);
        if (std::find(deps.begin(), deps.end(), type_slot) != deps.end()) result.push_back(i);
    }
    return result;
}
std::uint16_t& box_flags(std::uint8_t* store, unsigned local) {
    auto table = *reinterpret_cast<std::uint16_t**>(store + 248);
    if (!table || local >= map_capacity(store)) throw std::runtime_error("map data box flags are not initialized");
    return table[local];
}
// Game_DeferredMapUpdate 0x4D9AA0 consumes the island switch and the two deferred IPL-set flags;
// Change sets 0xC27740 own the world while content manager +380 == 2 (a map change is running); (byte)+384 & 7
// is a pending change-set loading screen. +385 is NOT a busy flag: core init (0x140C256AC) sets it to 1 and
// nothing else writes it, so testing it refused every live map switch.
// world_flush: byte 0x143D7A478 (set by 0x50CAE0, consumed by 0x4D9AA0 -> world flush 0x4DB250, which removes every
// static bound and map and flushes the render thread).
std::string busy_state(const void* child_map, std::uint32_t island, std::uint8_t ipl_a, std::uint8_t ipl_b,
                       const std::uint8_t* content, std::uint8_t world_flush = 0) {
    if (child_map) return "a map change set or island switch is in progress";
    if (island) return "an island switch is pending";
    if (ipl_a || ipl_b) return "an IPL group update is pending";
    if (world_flush) return "a world flush is pending";
    if (!content) return "the content manager is not initialized";
    if (*reinterpret_cast<const std::int32_t*>(content + 380) == 2 || (content[384] & 7))
        return "the game is in a content transition";
    return {};
}
struct Guard {
    std::size_t rva, size;
    const char* sha;
};
// Map-store functions SandLoader calls, with whole-body SHA-256 guards.
constexpr std::array guards{
    Guard{0x934650, 114, "4d63508f666510fe5833ead5979105480b3148d9d6875bc44325bc5a0380a54c"},    // SafeRemove
    Guard{0x934af0, 34, "152a9c51e14c90b9744abe226cdb863cd152683a12ca17dc9acae415ebf4bb66"},     // SetStreamable
    Guard{0x9344c0, 318, "49904bf5a16ad71d8aa9cafe9969f31dd81c306d522977cb552ae4d9a5622443"},    // Remove (vt[9])
    Guard{0x933b90, 513, "3687a4ef05b86b965743a0edc21c4b1e324091c3c7e231a72caf1c1449ffe209"},    // FinishLoading
    Guard{0x928f70, 287, "997ef953552ec3dc73f6aac3dd2b4df5731839a521bf0943df41a2cdea14d6ae"},    // InitFromData
    Guard{0x9369a0, 1232, "cca621a43c38a00a52de17b990346a3344efef03c181a22eed3726c84d47a351"},   // cache restore
    Guard{0x92ce10, 1121, "308976df6b8bdbfba65bbf374f3dce4106fd7eea46bf1edc9b8a92c77151abaf"},   // box select
    Guard{0x92d280, 534, "ce062ff2fb05363a727ae4d08f95dc16b9a69dfb1fb6c9aaedd5da7f0ce5a83d"},    // box requests
    Guard{0x936610, 697, "e38b4241c85a5c637b0a2c13f7af479616ed4763da3fa54093103cae4aa88d5b"},    // ApplyIplSet
    Guard{0x4d9aa0, 1285, "f36f71ae5d7578ac6ae8f6c822ea32fbd37bfb93f756fb9183173cfe212044f4"},   // deferred map update
    Guard{0xc27740, 1849, "05cf23e451c07a5072d15d8dccf470b9cdf918eaa45f0a60b89cddebb1ed0cb3"},   // ExecuteChangeSet
    Guard{0x32a30, 4, "2bf2889bb2a8ebb79a19eb2c45aaa37b33367722dadaa84e085852944b641e59"},       // GetNumRefs
    Guard{0x2b790, 168, "53ed29e2dbe3b3b693d47bc945d6f5eb4fd355ad9852f3b39a749f9bcebe9bb9"},     // FindSlot
    Guard{0x272f0, 40, "7625fda6121e410b5ba781077e7300beb814fc09178d8683208828c395fd4e73"},      // AddRef
    Guard{0x276a0, 111, "be758a20517d3d5c0abbbc657b2111803bf2c8a0f45dd98edcac702f34a416a7"},     // RemoveRef
    Guard{0xcebba0, 105, "b01232c700a43806381337d347d9730f4acd9bf55c7253f26e8c3909367a2c8b"},    // ClearRequiredFlag
    Guard{0xce4cd0, 1315, "1d6f12f657cfdd1b7a9790ab3c0359cc93deadf0b6e55a07029677ad4a03c715"}};  // RemoveObject
}  // namespace
std::string NativeMapData::unsupported(std::uint8_t* image) {
    if (!image) return "no verified game image";
    for (const auto& guard : guards)
        if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
            return std::format("function RVA {:x} differs", guard.rva);
    auto store = image + 0x3ed9110;
    auto vtable = *reinterpret_cast<std::uint8_t***>(store);
    if (vtable != reinterpret_cast<std::uint8_t**>(image + 0x2612200)) return "map data store vtable differs";
    if (vtable[9] != image + 0x9344c0 || vtable[22] != image + 0x272f0 || vtable[23] != image + 0x276a0 ||
        vtable[25] != image + 0x32a30)
        return "map data store callbacks differ";
    return {};
}
NativeMapData::NativeMapData(std::uint8_t* image)
    : image_(image), store_(image ? image + 0x3ed9110 : nullptr), streaming_(image) {
    if (auto reason = unsupported(image); !reason.empty())
        throw std::runtime_error("unsupported native map data: " + reason);
}
unsigned NativeMapData::first() const { return *reinterpret_cast<unsigned*>(store_ + 8); }
std::optional<unsigned> NativeMapData::local(std::uint32_t index) const {
    if (index < first() || index - first() >= map_capacity(store_) || !map_definition(store_, index - first()))
        return std::nullopt;
    return index - first();
}
map_data::Definition NativeMapData::definition(unsigned local) const { return read_definition(store_, local); }
std::vector<unsigned> NativeMapData::descendants(unsigned local) const { return map_descendants(store_, local); }
unsigned NativeMapData::depth(unsigned local) const { return map_depth(store_, local); }
std::vector<unsigned> NativeMapData::dependants(unsigned type_slot) const {
    return map_type_dependants(store_, type_slot);
}
StreamingState NativeMapData::state(unsigned local) const {
    if (!map_definition(store_, local)) throw std::runtime_error("map data slot is not registered");
    return streaming_.inspect(first() + local);
}
bool NativeMapData::ignored(unsigned local) const { return box_flags(store_, local) & 4; }
bool NativeMapData::selected(unsigned local) const { return box_flags(store_, local) & 1; }
void NativeMapData::set_ignored(unsigned local, bool value) const {
    box_flags(store_, local);
    reinterpret_cast<void (*)(void*, unsigned, bool)>(image_ + 0x934af0)(store_, local, !value);
    if (ignored(local) != value) throw std::runtime_error("map streamability did not change");
}
void NativeMapData::remove(unsigned local) const {
    auto state = this->state(local);
    if ((state.flags & 3) != 1 || state.references != 1 || (state.flags & 0xfbfffc))
        throw std::runtime_error("map data slot is not exclusively owned by its loader");
    reinterpret_cast<void (*)(void*, unsigned)>(image_ + 0x934650)(store_, local);
}
std::string NativeMapData::busy() const {
    return busy_state(*reinterpret_cast<void**>(image_ + 0x3ed9590),
                      *reinterpret_cast<std::uint32_t*>(image_ + 0x3d73f44), image_[0x3e82cb1], image_[0x3e82cb2],
                      *reinterpret_cast<std::uint8_t**>(image_ + 0x29cafc8), image_[0x3d7a478]);
}
namespace {
// StaticBounds pool (fwAssetStore layout): +64 data, +72 per-slot flags (bit7 = free), +80 capacity, +84 stride 16.
std::uint8_t* bounds_entry(std::uint8_t* store, unsigned local) {
    auto data = *reinterpret_cast<std::uint8_t**>(store + 64);
    auto valid = *reinterpret_cast<std::uint8_t**>(store + 72);
    auto capacity = *reinterpret_cast<unsigned*>(store + 80);
    auto stride = *reinterpret_cast<unsigned*>(store + 84);
    if (!data || !valid || capacity > 0x10000 || stride != 16)
        throw std::runtime_error("static bounds store is not initialized");
    if (local >= capacity || (valid[local] & 0x80)) return nullptr;
    return data + 16ull * local;
}
std::uint16_t& bounds_box_flags(std::uint8_t* store, unsigned local) {
    auto table = *reinterpret_cast<std::uint16_t**>(store + 232);
    if (!table || local >= *reinterpret_cast<unsigned*>(store + 80))
        throw std::runtime_error("static bounds box flags are not initialized");
    return table[local];
}
// Extents store+216: 32 B per slot, min (16 B) then max (16 B); SetResource 0x93A450 treats any axis with min > max as
// never initialised and only then grows them (disassembly 0x14093A4C4..0x14093A4DE).
BoundsSlot bounds_slot(std::uint8_t* store, unsigned local) {
    auto entry = bounds_entry(store, local);
    if (!entry) throw std::runtime_error("static bounds slot is not registered");
    BoundsSlot slot;
    slot.flags = *reinterpret_cast<std::uint16_t*>(entry + 14);
    auto table = *reinterpret_cast<const float**>(store + 216);
    if (!table) throw std::runtime_error("static bounds extents are not initialized");
    map_data::Box box;
    std::memcpy(box.min.data(), table + 8ull * local, 12);
    std::memcpy(box.max.data(), table + 8ull * local + 4, 12);
    bool valid = true;
    for (int i = 0; i < 3; ++i) valid = valid && box.min[i] <= box.max[i];
    if (valid) slot.extents = box;
    slot.detail = bounds_box_flags(store, local) >> 6;
    return slot;
}
// Copy -> source map store+512 (u16 bucket count +520, bucket = copy % count, nodes {u32 copy, u32 source, next +8});
// GetDependencies 0x93B650 reads the same map but loops forever when a node is missing, so it is not called.
std::vector<unsigned> bounds_copies(std::uint8_t* store, unsigned source) {
    std::vector<unsigned> result;
    auto buckets = *reinterpret_cast<std::uint8_t* const**>(store + 512);
    auto count = *reinterpret_cast<std::uint16_t*>(store + 520);
    if (!buckets || !count) return result;
    auto capacity = *reinterpret_cast<unsigned*>(store + 80);
    for (unsigned local = 0; local < capacity; ++local) {
        auto entry = bounds_entry(store, local);
        if (!entry || !(*reinterpret_cast<std::uint16_t*>(entry + 14) & bounds_copy)) continue;
        unsigned steps = 0;
        for (auto node = buckets[local % count]; node; node = *reinterpret_cast<std::uint8_t* const*>(node + 8)) {
            if (++steps > 0x10000) throw std::runtime_error("static bounds copy map is corrupt");
            if (*reinterpret_cast<const unsigned*>(node) != local) continue;
            if (*reinterpret_cast<const unsigned*>(node + 4) == source) result.push_back(local);
            break;
        }
    }
    return result;
}
// Static-bounds store functions SandLoader calls, with whole-body SHA-256 guards for this game build.
constexpr std::array bounds_guards{
    Guard{0x93a810, 149,
          "df6c12827f4b5402a2a87d4cf50769112c252fe1e1f980ac5457e42faf880f97"},  // StaticBounds_Remove (vt[9])
    Guard{0x93a8b0, 282, "c2a2c7d479a1936787ba239f8cd32ecb88a38b22b5c7613d00a05f7751193e6c"},  // DestroyPhysicsInsts
    Guard{0x93a450, 433, "7df64e5549031afff4ac4f96cbf85fb39fd6d1e470771552f01a0b292e19d4c0"},  // SetResource (vt[44])
    Guard{0x93b0e0, 519, "5565550132a0a5d8f699c223efa6a201705e85a2b428d8729cd2ad27a69ce399"},  // CreatePhysicsInsts
    Guard{0x93aef0, 204, "7634ef7cf0a4ec54ecadebc4ba3f910ed7bde9114379292fc0735041e1d8be0e"},  // Load (vt[11])
    Guard{0x9515e0, 160,
          "12d665521b5e4b0a588943367b90331c70339f3e2d3d6115b9ea7a74e36d2cf2"},  // LoadResourceFile (vt[43])
    Guard{0x93b650, 134,
          "fc1352191b6475919d41ee7e60a774473d8d43335a9be9cbb972d94ae7b43341"},  // GetDependencies (vt[27])
    Guard{0x951580, 45, "3ae5a49f6e468e9b68b509668c2b0fae3ed6a8b7d860f29f679301c11e5fcdb8"},   // GetNumRefs (vt[25])
    Guard{0x9514e0, 102, "84cc9abebdf66e35492ece81d98ae55a9936e0943b224197192a70228632df41"},  // RemoveRef (vt[23])
    Guard{0x15b0d0, 176,
          "8d5cec5c187cc67cc837e8e8c5249f3466dc8d6a4ee7dd3df2ad9fa5382fe82b"},  // AssetStore_RegisterByName (vt[7])
    Guard{0x92d520, 165,
          "45c3bb74d5f3438fe43732916ecde5fb07ec61dc71a02cdacdee66eb373ec08a"},  // BoxStreamer_HasLoadedAround
    Guard{0x104c360, 260,
          "38ef6cafc6cf7a3e9ef729bf9d11a1edbf229cea7c742915a14d1da154e7385a"},  // StaticBounds_UpdateStreaming
    Guard{0x1055050, 894,
          "c00649334a44f023ca271ef5070238a5985d5ab9c564d3b8385c156fbdcb79a6"},  // BoundsPhysics_CreateInst
    Guard{0x10553d0, 117,
          "b544f5cc8d225fed61b4c8fa2635514ca622b794f5baf9817011d46fea8af0cd"},  // BoundsPhysics_DestroyInst
    Guard{0x1079980, 439,
          "110624628f3a3b47f23beddb098b4eab46f3a6e3bc1513faf35f2ba7227d1973"},  // phSim_DeleteObject (deferral)
    Guard{0x107eef0, 518,
          "1f4d6dbccf76ae67cc03d245e2b57833d6dce4660e5e7ec47661ed248720b02b"},  // phSim_CommitDeferredAddsDeletes
    Guard{0x939bb0, 587,
          "cc2824f672b304518f94da24fd2944590f0bea26a4419749745be06f735616ce"},  // StaticBounds_CacheRestore
    Guard{0x4d9aa0, 1285,
          "f36f71ae5d7578ac6ae8f6c822ea32fbd37bfb93f756fb9183173cfe212044f4"}};  // Game_DeferredMapUpdate (flush byte)
// Store vtable 0x142612820 entries the switch relies on (index, RVA).
constexpr std::array<std::pair<unsigned, std::size_t>, 12> bounds_vtable{{{7, 0x15b0d0},
                                                                          {8, 0x15b180},
                                                                          {9, 0x93a810},
                                                                          {11, 0x93aef0},
                                                                          {14, 0x329c0},
                                                                          {21, 0x93b980},
                                                                          {22, 0x9514b0},
                                                                          {23, 0x9514e0},
                                                                          {25, 0x951580},
                                                                          {27, 0x93b650},
                                                                          {43, 0x9515e0},
                                                                          {44, 0x93a450}}};
}  // namespace
std::string NativeBounds::unsupported(std::uint8_t* image) {
    if (!image) return "no verified game image";
    if (auto reason = NativeMapData::unsupported(image); !reason.empty()) return "map data: " + reason;
    for (const auto& guard : bounds_guards)
        if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
            return std::format("function RVA {:x} differs", guard.rva);
    auto store = image + 0x3ed8d80;
    auto vtable = *reinterpret_cast<std::uint8_t***>(store);
    if (vtable != reinterpret_cast<std::uint8_t**>(image + 0x2612820)) return "static bounds store vtable differs";
    for (const auto& [index, rva] : bounds_vtable)
        if (vtable[index] != image + rva) return std::format("static bounds store callback {} differs", index);
    // Physics interface store+448 (CreateInst [1] / DestroyInst [2]) and the deferred physics delete byte (set at physics init).
    auto physics = *reinterpret_cast<std::uint8_t**>(store + 448);
    if (physics != image + 0x28d4b48 ||
        *reinterpret_cast<std::uint8_t***>(physics) != reinterpret_cast<std::uint8_t**>(image + 0x2656f70))
        return "static bounds physics interface differs";
    auto interface_vtable = *reinterpret_cast<std::uint8_t***>(physics);
    if (interface_vtable[1] != image + 0x1055050 || interface_vtable[2] != image + 0x10553d0)
        return "static bounds physics callbacks differ";
    if (image[0x4469f33] != 1) return "deferred physics deletes are not enabled";
    auto capacity = *reinterpret_cast<unsigned*>(store + 80);
    if (*reinterpret_cast<unsigned*>(store + 84) != 16 || !capacity || capacity > 0x10000 ||
        !*reinterpret_cast<void**>(store + 64) || !*reinterpret_cast<void**>(store + 72) ||
        !*reinterpret_cast<void**>(store + 216) || !*reinterpret_cast<void**>(store + 232))
        return "static bounds store layout differs";
    return {};
}
NativeBounds::NativeBounds(std::uint8_t* image)
    : image_(image), store_(image ? image + 0x3ed8d80 : nullptr), streaming_(image) {
    if (auto reason = unsupported(image); !reason.empty())
        throw std::runtime_error("unsupported native static bounds: " + reason);
}
unsigned NativeBounds::first() const { return *reinterpret_cast<unsigned*>(store_ + 8); }
std::optional<unsigned> NativeBounds::local(std::uint32_t index) const {
    if (index < first() || index - first() >= *reinterpret_cast<unsigned*>(store_ + 80) ||
        !bounds_entry(store_, index - first()))
        return std::nullopt;
    return index - first();
}
BoundsSlot NativeBounds::slot(unsigned local) const { return bounds_slot(store_, local); }
std::vector<unsigned> NativeBounds::copies(unsigned source) const { return bounds_copies(store_, source); }
StreamingState NativeBounds::state(unsigned local) const {
    if (!bounds_entry(store_, local)) throw std::runtime_error("static bounds slot is not registered");
    return streaming_.inspect(first() + local);
}
bool NativeBounds::ignored(unsigned local) const { return bounds_box_flags(store_, local) & 4; }
bool NativeBounds::selected(unsigned local) const { return bounds_box_flags(store_, local) & 1; }
// The same write SetGroupEnabled 0x931E90 and SetDisabledCore 0xC70C80 perform (main thread).
void NativeBounds::set_ignored(unsigned local, bool value) const {
    auto& flags = bounds_box_flags(store_, local);
    flags = static_cast<std::uint16_t>(value ? flags | 4u : flags & ~4u);
}
bool NativeBounds::drain(std::span<const unsigned> locals) const {
    std::vector<std::uint32_t> indices;
    for (auto local : locals) {
        if (!bounds_entry(store_, local)) throw std::runtime_error("static bounds slot is not registered");
        indices.push_back(first() + local);
    }
    return streaming_.drain(indices);
}
}  // namespace sandloader
