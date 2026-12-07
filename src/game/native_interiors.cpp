#include "native_interiors.hpp"
#include "core/native_ui.hpp"
#include "sandloader/map_data.hpp"
#include <windows.h>
#include <MinHook.h>
#include <intrin.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>

namespace sandloader::native_interiors {
namespace {
struct Guard {
    std::size_t rva, size;
    const char* sha;
};
// Called and hooked game functions, with whole-body SHA-256 guards.
constexpr std::array guards{
    // Called.
    Guard{0x931640, 301,
          "e3f0eb6b9ef327cb5392b72384750e1147be121757457acdac5ffd22f169b003"},  // MapDataStore_RequestGroup
    Guard{0x931770, 823,
          "1e87a1058768afe242ec120221c4366fcba71c5e9b5d0d509acdcc6f0581fac8"},  // MapDataStore_RemoveGroup
    Guard{0xc56950, 343,
          "e71ce0d12cf836564c8aef798d72d78469a5fb9fe01d38799288a8b8a448f764"},  // CompositeImapEntities_SetState
    Guard{0x931e90, 1060,
          "02985e74333b54b3a28158b6df95316beecf86f089e3be558b246a7837ef4e8a"},  // StaticBounds_SetGroupEnabled
    Guard{0xc39930, 455,
          "6780e05e9d2ce1fa9afc16d2f1b204708c5d83f1fe169f69f99ad8e9cf304d58"},  // InteriorProxy_FindByMapSlot
    Guard{0x15a9c0, 34, "f4f66a5fa587e6421a046bfd2860fd037a28f0ae710def5a5689d635afbc8cd8"},  // Pool_GetIndex
    Guard{0xc14aa0, 60,
          "4003e514f71ce8384551f837239775bccb0dc53c671ecdd0a6a3a04a04ded486"},  // Entity_GetInteriorLocation
    Guard{0xc6ef10, 251, "c0d6ff669644a609795c4389698fc315c63b9823817b9457b4dca25bcec80c27"},  // ActivateEntitySet
    Guard{0xc70be0, 155, "1e2e9a8cebc212527526f4d61a6fea3d0fb02ebf52bab9c4ada36ad96efd9e4d"},  // DeactivateEntitySet
    Guard{0xc70ba0, 53, "1252998237f4b2641140ea491c9cc421f14564208f25f257f51910f44b3c3a4f"},   // FindEntitySet
    Guard{0xc2e780, 2311,
          "f024b39eea70a2d7f6f319fd278097e521e86a031964d0fbe9adaec716327344"},  // CreateStaticBounds (post-hooked)
    Guard{0xc3caa0, 3737,
          "31794d57b9f2c93f6f7aaf95d8f0a6bd7fc71d10a45fddfb7db4d2420fe6bad4"},  // level init (call site 0xC3D769)
    Guard{0x9346d0, 47, "23e840e657e7bac9bbd0fb8f8616699999019c030004c53531534819b81fb4aa"},  // IsScriptManaged
    // Relied upon (behaviour the design assumes).
    Guard{0xc6ffa0, 1524,
          "3dff884a10ba1bd0b95c80b9dde964cfb91148306b9a1a577016733d57548c90"},  // proxy ImmediateStateUpdate
    Guard{0xc3f290, 806, "c0eaf96474e7074d7a5b5b60cfc32f8312f2b43548a6492814089adc374587ae"},  // UpdateMapPin
    Guard{0xc3f200, 139, "42e47a97db95c8db661cd5cb0348959d811f2df5aa9203bfd8c81c2156be7a10"},  // SetRequestedState
    Guard{0xc65120, 792,
          "3cfa883c7146a291246cfff282394b548fc713982824b1d58d1ef7845f87e0a7"},  // CInteriorInst destructor
    Guard{0xc6eb70, 928,
          "7952698c0b0d023c4efb046c608520496cfca04cef4ba08c1c086e88e684af35"},  // InitEntityFromDefinition
    Guard{0xc69c70, 2577, "ae18764aa60a1bd6642b9221c5bf4c014d04b836dc508dfd2fa6c8c77294f6b8"},  // Depopulate
    Guard{0xc5a2b0, 272, "f7e6b0f8772043421827cad385f8862c7a079a2cf1f2dae7d32dcdabb3970e44"},   // InitMloProxies
    Guard{0xc5a3c0, 913, "fa686cc1158a65b8259a35abb0ffaf8f6bcaff768a2a7ad5620c8ad0e013d6c6"},   // InteriorProxy_Create
    Guard{0xc6f300, 698, "cc2867e5984a98b227b3512ed6b36dfec452d13855fa69339ae71487b8594116"},   // InitFromInstanceDef
    Guard{0xc712c0, 1011, "1bf439a104355766fe47a3612a3fa8748c0223b2ed932bd2e121d0379632b2e1"},  // proxy cache load
    Guard{0xc3da80, 1046, "5ceb688a60b91cbf7f03d3279a0cd9f4091f45d4510d482fb46c7fb10127705f"},  // SortPool
    Guard{0x928d20, 583, "6e545ac8832620619063ae6d3e53e574a0755c39001e82aab141d559bdb5b53e"},   // CreateEntityFromDef
    Guard{0xc59ea0, 353, "055a9919c84c408947e77ad8f5f6c6f60dfefd05906c3f77c0a413f777d11ca7"},  // MapDataContents_Remove
    Guard{0x224a7f0, 194,
          "71ffa7035483e6ff99c5d357ff874bf039c6bc70eb2f8fdd59cdf30d708673bb"},  // REMOVE_IPL reference sequence
    Guard{0xc4d0a0, 294,
          "97d613ae5e38662d702bef346894ab513f08af8a0c98a9b65de7009985c8561d"},  // InteriorProxyPool_Create
    Guard{0xd4ef80, 128,
          "ccb9e81ea3eed74246d425c80eec0bb0f7add6ff0cb9267c3d6c2c3b4661cccf"},  // ped factory (0x14434A958)
    Guard{0x1d56cf0, 314,
          "879e454d6dbfcbd62bd677d1d9975436ec7fd71f482d5752b2385660a75a648d"}};  // DISABLE_INTERIOR player test
constexpr std::size_t level_init_return = 0xc3d76e, change_set_return = 0xc27d8a;
constexpr const char* static_bounds_sha = "f024b39eea70a2d7f6f319fd278097e521e86a031964d0fbe9adaec716327344";
// Rel32 call at site targeting target.
bool calls(const std::uint8_t* image, std::size_t site, std::size_t target) {
    if (image[site] != 0xe8) return false;
    std::int32_t offset;
    std::memcpy(&offset, image + site + 1, 4);
    return site + 5 + static_cast<std::ptrdiff_t>(offset) == target;
}
// CInteriorProxy pool pointer, encrypted as in FindByMapSlot 0xC39930 (EncFlag 0x1442EA618, EncA +620, EncB +628).
std::uint8_t* decode_pool(std::uint8_t flag, std::uint64_t a, std::uint64_t b) {
    if (!(flag & 1)) return nullptr;
    auto v = std::rotl(b, 28);
    return reinterpret_cast<std::uint8_t*>(~std::rotl(std::rotl(v ^ a, 32), static_cast<int>((v & 0x1f) + 3)));
}
std::uint8_t* proxy_pool(std::uint8_t* image) {
    return decode_pool(image[0x42ea618], *reinterpret_cast<std::uint64_t*>(image + 0x42ea620),
                       *reinterpret_cast<std::uint64_t*>(image + 0x42ea628));
}
// Pool: +8 data, +16 per-slot flags (bit 7 free), +24 count, +28 stride.
PoolUse pool_use(const std::uint8_t* pool) {
    if (!pool) throw std::runtime_error("the interior proxy pool is not created");
    auto flags = *reinterpret_cast<std::uint8_t* const*>(pool + 16);
    auto count = *reinterpret_cast<const std::int32_t*>(pool + 24);
    if (!flags || count < 0 || count > 0x10000) throw std::runtime_error("the interior proxy pool is invalid");
    PoolUse use{static_cast<unsigned>(count), 0};
    for (int i = 0; i < count; ++i)
        if (!(flags[i] & 0x80)) ++use.used;
    return use;
}
Proxy read_proxy(const std::uint8_t* pool, const std::uint8_t* proxy) {
    auto data = *reinterpret_cast<std::uint8_t* const*>(pool + 8);
    auto stride = *reinterpret_cast<const std::int32_t*>(pool + 28);
    if (!data || stride != 224 || proxy < data) throw std::runtime_error("the interior proxy pool layout differs");
    Proxy result;
    result.index = static_cast<unsigned>((proxy - data) / stride);
    result.archetype = *reinterpret_cast<const std::uint32_t*>(proxy + 212);
    result.state = proxy[40];
    for (int i = 30; i < 38; ++i)
        if (proxy[i] != 1) result.requested = true;
    auto flags = *reinterpret_cast<const std::uint16_t*>(proxy + 28);
    result.pinned = flags & 0x400;
    result.disabled = flags & 0x2000;
    result.exit_portals = flags & 0x1ff;
    result.group = proxy[43];
    result.slot = *reinterpret_cast<const std::int32_t*>(proxy + 16);
    std::memcpy(result.entities.min.data(), proxy + 112, 12);
    std::memcpy(result.entities.max.data(), proxy + 128, 12);
    std::memcpy(result.position.data(), proxy + 96, 12);
    std::memcpy(result.rotation.data(), proxy + 80, 16);
    auto sets = *reinterpret_cast<const std::uint8_t* const*>(proxy + 192);
    auto count = *reinterpret_cast<const std::uint16_t*>(proxy + 200);
    if (sets && count <= 150)
        for (unsigned i = 0; i < count; ++i)
            result.sets.emplace_back(*reinterpret_cast<const std::uint32_t*>(sets + 12 * i),
                                     *reinterpret_cast<const std::uint32_t*>(sets + 12 * i + 8));
    return result;
}
// strStreamingInfoManager 0x1442F9E48 +344: index -> previous handle for every registration that replaced an
// earlier archive's file (directory registration 0xCE3320 inserts it when an overlay archive shadows a name).
bool overridden(const std::uint8_t* manager, unsigned index) {
    auto buckets = *reinterpret_cast<const std::uint8_t* const* const*>(manager + 344);
    auto count = *reinterpret_cast<const std::uint16_t*>(manager + 352);
    if (!buckets || !count) return false;
    unsigned steps = 0;
    for (auto node = buckets[index % count]; node; node = *reinterpret_cast<const std::uint8_t* const*>(node + 8)) {
        if (++steps > 0x100000) throw std::runtime_error("the streaming override map is corrupt");
        if (*reinterpret_cast<const unsigned*>(node) == index) return true;
    }
    return false;
}
map_data::Box box_of(const std::array<float, 6>& extents) {
    return {{extents[0], extents[1], extents[2]}, {extents[3], extents[4], extents[5]}};
}
// ---- shared level-init state ----------------------------------------------------------------------------------
struct Shared {
    std::mutex mutex;
    std::uint8_t* image = nullptr;
    std::vector<LiveInteriorPackage> packages;
    std::map<std::string, bool, std::less<>> enabled;
    Trace trace;
    bool armed = false;
    std::string unavailable = "not armed";
};
Shared& shared() {
    static Shared value;
    return value;
}
using StaticBounds = std::int64_t (*)(int);
StaticBounds static_bounds_original = nullptr;
// The game side of the level-init activation, injected so tests can drive it.
struct Activation {
    std::function<std::optional<unsigned>(std::string_view)> slot;
    std::function<std::uint32_t(unsigned)> flags;
    std::function<std::optional<Proxy>(unsigned)> proxy;
    std::function<bool(unsigned)> ignored;
    std::function<void(unsigned)> request;
    std::function<void(const std::string&)> log;
};
// Every map of an enabled package, parents first; a package with any map the game does not hold exactly as
// classified stays hidden as a whole (RequestGroup would also show its parents, and an interior map without
// its proxy crashes the game when it streams in: InitEntityFromDefinition 0xC6EB70 has no null check).
void activate_packages(const std::vector<LiveInteriorPackage>& packages,
                       const std::function<bool(const std::string&)>& enabled, const Activation& game,
                       std::string_view reason) {
    for (const auto& package : packages) {
        if (!enabled(package.mod_id)) continue;
        std::vector<unsigned> slots;
        std::string problem;
        for (const auto& map : package.maps) {
            auto slot = game.slot(map.name);
            if (!slot) {
                problem = map.name + " is not registered";
                break;
            }
            auto flags = game.flags(*slot);
            if (!(flags & 0x100) || (flags & 0xc00) != 0x800) {
                problem = std::format("{} (flags {:#x}) is not an initialised script-managed map", map.name, flags);
                break;
            }
            if (map.interior) {
                auto proxy = game.proxy(*slot);
                if (!proxy || proxy->archetype != map.archetype) {
                    problem = map.name + " has no interior proxy";
                    break;
                }
            }
            slots.push_back(*slot);
        }
        if (!problem.empty()) {
            game.log(
                std::format("ERROR SL496 LIVE INTERIOR {}: mod={} stays hidden: {}", reason, package.mod_id, problem));
            continue;
        }
        for (std::size_t i = 0; i < slots.size(); ++i) {
            if (game.ignored(slots[i])) game.request(slots[i]);
            game.log(std::format("SL412 LIVE INTERIOR {}: requested mod={} map={} slot={} visible={}", reason,
                                 package.mod_id, package.maps[i].name, slots[i], !game.ignored(slots[i])));
        }
    }
}
// Requests the enabled live-interior maps once the proxies and their collision groups exist (after
// Fixup + SortPool + CreateStaticBounds), before the world streams in.
void activate(std::string_view reason) noexcept {
    auto& s = shared();
    std::lock_guard lock(s.mutex);
    if (!s.armed) return;
    try {
        NativeInteriors game(s.image);
        Activation ops{[&](std::string_view name) { return game.slot(name); },
                       [&](unsigned slot) { return game.flags(slot); },
                       [&](unsigned slot) { return game.proxy(slot); },
                       [&](unsigned slot) { return game.maps().ignored(slot); },
                       [&](unsigned slot) { game.request(slot); },
                       [&](const std::string& line) { s.trace("{}", line); }};
        activate_packages(s.packages, [&](const std::string& id) { return s.enabled[id]; }, ops, reason);
    } catch (const std::exception& e) {
        s.trace("ERROR SL496 LIVE INTERIOR {} activation failed: {}", reason, e.what());
    }
}
std::int64_t static_bounds_hook(int change_set) {
    auto result = static_bounds_original(change_set);
    auto from = reinterpret_cast<std::uint8_t*>(_ReturnAddress());
    auto image = shared().image;
    if (image && from == image + level_init_return)
        activate("level init");
    else if (image && from == image + change_set_return)
        activate("map change set");
    return result;
}
}  // namespace
std::string unsupported(std::uint8_t* image) {
    if (!image) return "no verified game image";
    for (const auto& guard : guards)
        if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
            return std::format("function RVA {:x} differs", guard.rva);
    if (!calls(image, 0xc3d769, 0xc2e780) || !calls(image, 0xc27d85, 0xc2e780))
        return "CreateStaticBounds call sites differ";
    auto vt = [&](std::size_t table, unsigned index) {
        return reinterpret_cast<std::uint8_t* const*>(image + table)[index];
    };
    if (vt(0x262b778, 0) != image + 0xc8a970) return "interior proxy vtable differs";
    if (vt(0x262b4a0, 6) != image + 0xc8a8f0 || vt(0x262b4a0, 11) != image + 0xc6eb70)
        return "interior instance vtable differs";
    if (vt(0x2671680, 9) != image + 0x1332310) return "MLO archetype vtable differs";
    if (vt(0x2633250, 1) != image + 0xd4f030) return "ped factory vtable differs";
    if (auto reason = NativeMapData::unsupported(image); !reason.empty()) return "map data: " + reason;
    return {};
}
bool arm(const fs::path& executable, const Discovery& discovery, const Trace& trace) noexcept {
    auto& s = shared();
    try {
        std::lock_guard lock(s.mutex);
        if (s.armed) return true;
        s.trace = trace;
        std::vector<LiveInteriorPackage> packages;
        for (const auto& p : discovery.live_interiors)
            if (p.refusal.empty()) packages.push_back(p);
        if (packages.empty()) {
            s.unavailable = "no live interior packages";
            return false;
        }
        auto image = native_ui::supported_image(executable);
        if (!image) throw std::runtime_error("the executable is not the supported build");
        if (auto reason = unsupported(image); !reason.empty()) throw std::runtime_error(reason);
        NativeStreaming check(image);
        Bytes original(2311);
        std::memcpy(original.data(), image + 0xc2e780, original.size());
        auto mh = MH_Initialize();
        if (mh != MH_OK && mh != MH_ERROR_ALREADY_INITIALIZED) throw std::runtime_error("hook initialization failed");
        if (MH_CreateHook(image + 0xc2e780, reinterpret_cast<void*>(&static_bounds_hook),
                          reinterpret_cast<void**>(&static_bounds_original)) != MH_OK)
            throw std::runtime_error("level-init hook unavailable");
        if (MH_EnableHook(image + 0xc2e780) != MH_OK) {
            MH_RemoveHook(image + 0xc2e780);
            throw std::runtime_error("level-init hook could not be enabled");
        }
        // Keeps function_matches accepting the hooked prologue (the guard table includes this function).
        try {
            native_ui::remember_hook(image + 0xc2e780, original, static_bounds_sha,
                                     reinterpret_cast<void*>(&static_bounds_hook));
        } catch (...) {
            MH_DisableHook(image + 0xc2e780);
            MH_RemoveHook(image + 0xc2e780);
            throw;
        }
        s.image = image;
        for (const auto& p : packages) {
            auto mod = std::find_if(discovery.packages.begin(), discovery.packages.end(),
                                    [&](const ModPackage& m) { return m.id == p.mod_id; });
            s.enabled[p.mod_id] = mod != discovery.packages.end() && mod->enabled;
        }
        s.packages = std::move(packages);
        s.armed = true;
        s.unavailable.clear();
        trace("SL410 LIVE INTERIOR guards matched; level-init hook armed for {} packages ({} proxies reserved)",
              s.packages.size(), live_interiors::reserved_proxies(discovery));
        return true;
    } catch (const std::exception& e) {
        s.unavailable = e.what();
        trace("WARN SL493 LIVE INTERIOR switching disabled; interior packs keep today's rules (disabled ones are not "
              "mounted): {}",
              e.what());
        return false;
    }
}
bool armed() {
    auto& s = shared();
    std::lock_guard lock(s.mutex);
    return s.armed;
}
std::string unavailable() {
    auto& s = shared();
    std::lock_guard lock(s.mutex);
    return s.unavailable;
}
void set_enabled(std::string_view id, bool value) {
    auto& s = shared();
    std::lock_guard lock(s.mutex);
    s.enabled[std::string(id)] = value;
}
bool enabled(std::string_view id) {
    auto& s = shared();
    std::lock_guard lock(s.mutex);
    auto found = s.enabled.find(id);
    return found != s.enabled.end() && found->second;
}

NativeInteriors::NativeInteriors(std::uint8_t* image) : image_(image), maps_(image), streaming_(image) {}
std::optional<unsigned> NativeInteriors::slot(std::string_view name) const {
    auto binding = streaming_.file(std::string(name) + ".ymap");
    if (!binding.supported || binding.index == UINT32_MAX) return std::nullopt;
    return maps_.local(binding.index);
}
namespace {
std::uint8_t* map_def(std::uint8_t* image, unsigned slot) {
    auto store = image + 0x3ed9110;
    auto data = *reinterpret_cast<std::uint8_t**>(store + 64);
    auto valid = *reinterpret_cast<std::uint8_t**>(store + 72);
    auto capacity = *reinterpret_cast<unsigned*>(store + 80);
    auto stride = *reinterpret_cast<unsigned*>(store + 84);
    if (!data || !valid || slot >= capacity || (valid[slot] & 0x80) || stride < 40 || stride > 4096)
        throw std::runtime_error("map data slot is not registered");
    return data + std::size_t(slot) * stride;
}
}  // namespace
std::uint32_t NativeInteriors::name_hash(unsigned slot) const {
    return *reinterpret_cast<std::uint32_t*>(map_def(image_, slot) + 12);
}
std::uint32_t NativeInteriors::flags(unsigned slot) const {
    return *reinterpret_cast<std::uint32_t*>(map_def(image_, slot) + 32);
}
bool NativeInteriors::pinned(unsigned slot) const {
    map_def(image_, slot);
    auto box = *reinterpret_cast<std::uint16_t**>(image_ + 0x3ed9110 + 248);
    return box && (box[slot] & 0x20);
}
std::optional<Proxy> NativeInteriors::proxy(unsigned slot) const {
    map_def(image_, slot);
    auto pool = proxy_pool(image_);
    if (!pool) return std::nullopt;
    auto found = reinterpret_cast<std::uint8_t* (*)(int)>(image_ + 0xc39930)(static_cast<int>(slot));
    if (!found) return std::nullopt;
    return read_proxy(pool, found);
}
PoolUse NativeInteriors::pool() const { return pool_use(proxy_pool(image_)); }
std::optional<Player> NativeInteriors::player() const {
    auto factory = *reinterpret_cast<std::uint8_t**>(image_ + 0x434a958);
    auto ped = factory ? *reinterpret_cast<std::uint8_t**>(factory + 8) : nullptr;
    if (!ped) return std::nullopt;
    Player result;
    std::memcpy(result.position.data(), ped + 0x90, 12);
    reinterpret_cast<void (*)(void*, std::uint32_t*)>(image_ + 0xc14aa0)(ped, &result.location);
    return result;
}
void NativeInteriors::request(unsigned slot) const {
    auto hash = name_hash(slot);
    reinterpret_cast<void (*)(void*, int, std::uint32_t, bool)>(image_ + 0x931640)(image_ + 0x3ed9110,
                                                                                   static_cast<int>(slot), hash, false);
    reinterpret_cast<void (*)(int, int)>(image_ + 0xc56950)(static_cast<int>(slot), 0);
}
void NativeInteriors::remove(unsigned slot) const {
    auto hash = name_hash(slot);
    reinterpret_cast<void (*)(int, int)>(image_ + 0xc56950)(static_cast<int>(slot), 15);
    reinterpret_cast<void (*)(void*, int, std::uint32_t)>(image_ + 0x931770)(image_ + 0x3ed9110, static_cast<int>(slot),
                                                                             hash);
}
void NativeInteriors::activate_set(unsigned slot, std::uint32_t set, std::uint32_t tint) const {
    map_def(image_, slot);
    auto proxy = reinterpret_cast<std::uint8_t* (*)(int)>(image_ + 0xc39930)(static_cast<int>(slot));
    if (!proxy) throw std::runtime_error("the interior proxy is missing");
    reinterpret_cast<void (*)(void*, std::uint32_t*)>(image_ + 0xc6ef10)(proxy, &set);
    auto index = reinterpret_cast<int (*)(void*, std::uint32_t*)>(image_ + 0xc70ba0)(proxy, &set);
    if (index < 0) throw std::runtime_error("the entity set was not activated");
    *reinterpret_cast<std::uint32_t*>(*reinterpret_cast<std::uint8_t**>(proxy + 192) + 12ull * index + 8) = tint;
}
void NativeInteriors::deactivate_set(unsigned slot, std::uint32_t set) const {
    map_def(image_, slot);
    auto proxy = reinterpret_cast<std::uint8_t* (*)(int)>(image_ + 0xc39930)(static_cast<int>(slot));
    if (!proxy) throw std::runtime_error("the interior proxy is missing");
    reinterpret_cast<void (*)(void*, std::uint32_t*)>(image_ + 0xc70be0)(proxy, &set);
}
std::string NativeInteriors::ownership(const LiveInteriorPackage& package) const {
    auto manager = image_ + 0x42f9e48;
    // Each map archive of the pack is one native archive; a file the game kept from another archive (a refused
    // duplicate registration) resolves elsewhere than its siblings.
    std::map<std::string, unsigned> archive_of;
    std::map<unsigned, std::string> pack_of;
    for (std::size_t i = 0; i < package.files.size(); ++i) {
        const auto& file = package.files[i];
        auto binding = streaming_.file(file);
        if (!binding.supported) continue;
        if (binding.index == UINT32_MAX) return file + " is not registered by the game";
        auto handle = streaming_.inspect(binding.index).handle;
        if ((handle & 0xc0000000) == 0x80000000) {
            auto records = *reinterpret_cast<std::uint8_t**>(image_ + 0x42f9bd0);
            auto count = *reinterpret_cast<std::uint16_t*>(image_ + 0x42f9bd8);
            if (!records || (handle & 0x3fffffff) >= count) return file + " has an invalid archive handle";
            std::memcpy(&handle, records + 104ull * (handle & 0x3fffffff) + 88, 4);
        }
        if (!handle || handle == UINT32_MAX) return file + " has no archive registration";
        if (native_interiors::overridden(manager, binding.index))
            return file + " has the same name as a file the game registered earlier (stock or another DLC)";
        const auto& archive = i < package.file_archives.size() ? package.file_archives[i] : std::string();
        auto id = handle >> 16;
        auto [known, first_seen] = archive_of.try_emplace(archive, id);
        if (known->second != id)
            return file + " is registered from another archive than the rest of " + archive +
                   " (a file of the same name exists elsewhere)";
        if (first_seen) {
            auto [owner, added] = pack_of.try_emplace(id, archive);
            if (!added && owner->second != archive)
                return archive + " and " + owner->second + " resolve to the same native archive";
        }
    }
    // Archetypes: every registered archetype of a package name must come from the package's own type files.
    std::set<unsigned> types;
    auto module = image_ + 0x3ed6620;
    auto first = *reinterpret_cast<unsigned*>(module + 8);
    for (const auto& file : package.files)
        if (file.ends_with(".ytyp")) {
            auto binding = streaming_.file(file);
            if (binding.supported && binding.index != UINT32_MAX && binding.index >= first)
                types.insert(binding.index - first);
        }
    struct Node {
        unsigned hash, model;
        const Node* next;
    };
    auto buckets = *reinterpret_cast<const Node* const**>(image_ + 0x444aff0);
    auto count = *reinterpret_cast<const std::uint16_t*>(image_ + 0x444aff8);
    if (!buckets || !count) return "the archetype registry is unavailable";
    for (auto hash : package.archetypes) {
        unsigned steps = 0;
        for (auto node = buckets[hash % count]; node; node = node->next) {
            if (++steps > 65536) return "the archetype registry is corrupt";
            if (node->hash == hash && !types.contains((node->model >> 16) & 0xfff))
                return std::format("archetype {:#010x} is already registered by another type file", hash);
        }
    }
    return {};
}
bool NativeInteriors::overridden(std::uint32_t index) const {
    return native_interiors::overridden(image_ + 0x42f9e48, index);
}
std::uint32_t NativeInteriors::archive(std::uint32_t index) const {
    auto handle = streaming_.inspect(index).handle;
    if ((handle & 0xc0000000) == 0x80000000) {
        auto records = *reinterpret_cast<std::uint8_t**>(image_ + 0x42f9bd0);
        auto count = *reinterpret_cast<std::uint16_t*>(image_ + 0x42f9bd8);
        if (!records || (handle & 0x3fffffff) >= count) return 0;
        std::memcpy(&handle, records + 104ull * (handle & 0x3fffffff) + 88, 4);
    }
    return !handle || handle == UINT32_MAX ? 0 : handle >> 16;
}

std::vector<Proxy> NativeInteriors::proxies() const {
    std::vector<Proxy> result;
    auto pool = proxy_pool(image_);
    if (!pool) return result;
    auto data = *reinterpret_cast<std::uint8_t**>(pool + 8);
    auto flags = *reinterpret_cast<std::uint8_t**>(pool + 16);
    auto count = *reinterpret_cast<std::int32_t*>(pool + 24);
    auto stride = *reinterpret_cast<std::int32_t*>(pool + 28);
    if (!data || !flags || count < 0 || count > 0x10000 || stride != 224)
        throw std::runtime_error("the interior proxy pool is invalid");
    for (int i = 0; i < count; ++i)
        if (!(flags[i] & 0x80)) result.push_back(read_proxy(pool, data + std::size_t(i) * stride));
    return result;
}
std::string NativeInteriors::blocker(unsigned slot, const map_data::Box& entities, bool unused) const {
    return interior_blocker(proxy(slot), player(), pinned(slot), entities, unused);
}
std::string interior_blocker(const std::optional<Proxy>& p, const std::optional<Player>&, bool map_pinned,
                             const map_data::Box&, bool unused) {
    if (p) {
        if (unused) {
            if (p->state) return "the interior is loaded (you or the camera are nearby)";
            if (p->requested) return "the game still uses the interior";
            if (p->pinned || map_pinned) return "a script keeps the interior in memory";
        }
    }
    return {};
}
// ---- switch logic ----------------------------------------------------------------------------------------------
std::string InteriorSwitch::blocker() const {
    if (auto reason = busy(); !reason.empty()) return "the game is busy (" + reason + ")";
    auto me = player();
    for (const auto& map : maps) {
        auto current = state(map.slot);
        if ((current.flags & 3) > 1) return "the interior map is still streaming";
        std::optional<Proxy> p;
        if (map.interior && !(p = proxy(map.slot))) return "the interior proxy is missing";
        if (auto reason = interior_blocker(p, me, map.interior && pinned(map.slot), map.entities, !on); !reason.empty())
            return reason;
    }
    return {};
}
bool InteriorSwitch::apply() {
    if (failed || reverting) throw std::runtime_error("interior switch requires rollback");
    if (applied) return true;
    try {
        if (phase == 0) {
            deadline = now() + pending_timeout;
            phase = 1;
            log(std::format("SL413 LIVE INTERIOR switch {} requested for {} maps", on ? "on" : "off", maps.size()));
        }
        if (phase == 1) {
            waiting = blocker();
            if (!waiting.empty()) {
                if (now() > deadline)
                    throw std::runtime_error("live interior switch timed out: " + waiting +
                                             "; nothing was changed. Select the mod again");
                return false;
            }
            touched = true;
            if (on) {
                for (const auto& map : maps)
                    if (ignored(map.slot)) request(map.slot);
                for (const auto& map : maps)
                    if (ignored(map.slot))
                        throw std::runtime_error(std::format("map slot {} stayed hidden after REQUEST_IPL", map.slot));
                publish(true);
                applied = true;
                log("SL414 LIVE INTERIOR switched on; the interior streams in when you approach it");
                return true;
            }
            // Children before parents: RemoveGroup also hides the parent and grandparent.
            for (auto map = maps.rbegin(); map != maps.rend(); ++map) remove(map->slot);
            publish(false);
            deadline = now() + unload_timeout;
            phase = 2;
        }
        if (phase == 2) {
            bool done = true;
            for (auto map = maps.rbegin(); map != maps.rend(); ++map) {
                if (!ignored(map->slot))
                    throw std::runtime_error(
                        std::format("map slot {} was requested again while it was being hidden", map->slot));
                auto current = state(map->slot);
                if (!(current.flags & 3)) continue;
                done = false;
                // A load that completed after RemoveGroup: remove it again (idempotent for hidden maps).
                if ((current.flags & 3) == 1) remove(map->slot);
            }
            if (!done) {
                if (now() > deadline)
                    throw std::runtime_error("live interior switch timed out: the interior map did not unload");
                return false;
            }
            applied = true;
            log("SL414 LIVE INTERIOR switched off; maps, collision and interior are hidden");
        }
        return true;
    } catch (...) {
        failed = true;
        throw;
    }
}
bool InteriorSwitch::rollback() {
    reverting = true;
    waiting.clear();
    if (restored) return true;
    if (!touched) {
        restored = true;
        return true;
    }
    if (on) {
        // Undo a show: hide again (children first); wait for loads in flight so nothing is left loaded.
        if (!deadline || phase != 3) {
            deadline = now() + unload_timeout;
            phase = 3;
        }
        for (auto map = maps.rbegin(); map != maps.rend(); ++map)
            if (!ignored(map->slot) || (state(map->slot).flags & 3) == 1) remove(map->slot);
        bool done = std::all_of(maps.begin(), maps.end(), [&](const Map& map) { return !(state(map.slot).flags & 3); });
        if (!done && now() <= deadline) return false;
        if (!done)
            log("WARN SL495 LIVE INTERIOR restore: a hidden map is still loaded; it unloads when it streams out");
        publish(false);
    } else {
        for (const auto& map : maps)
            if (ignored(map.slot)) request(map.slot);
        publish(true);
    }
    restored = true;
    log(std::format("SL415 LIVE INTERIOR previous state restored ({})", on ? "hidden" : "shown"));
    return true;
}

struct NativeInteriorTransaction::Impl {
    NativeInteriors game;
    Trace trace;
    InteriorSwitch change;
    Impl(std::uint8_t* image, const LiveInteriorPackage& package, bool enable, const Trace& sink)
        : game(image), trace(sink) {
        auto restart = [&](const std::string& why) {
            return std::runtime_error("Restart required: " + package.archive + ": " + why);
        };
        auto pool = game.pool();
        trace("SL417 LIVE INTERIOR proxy pool capacity={} used={} free={}", pool.capacity, pool.used,
              pool.capacity - pool.used);
        if (pool.used >= pool.capacity)
            throw restart(std::format("the interior proxy pool is full ({}/{})", pool.used, pool.capacity));
        if (auto reason = game.ownership(package); !reason.empty()) throw restart(reason);
        std::set<std::uint32_t> names;
        for (const auto& map : package.maps) names.insert(map.hash);
        for (const auto& map : package.maps) {
            auto slot = game.slot(map.name);
            if (!slot) throw restart(map.name + ".ymap is not registered by the game");
            auto flags = game.flags(*slot);
            if (!(flags & 0x100) || (flags & 0xc00) != 0x800)
                throw restart(
                    std::format("{}.ymap is not an initialised script-managed map (flags {:#x})", map.name, flags));
            auto def = game.maps().definition(*slot);
            if (def.parent && !names.contains(def.parent))
                throw restart(map.name + ".ymap has a parent outside the package in the game");
            if (map.interior) {
                auto proxy = game.proxy(*slot);
                if (!proxy || proxy->archetype != map.archetype)
                    throw restart(map.name + ".ymap has no interior proxy");
            }
            change.maps.push_back({*slot, map.hash, map.interior,
                                   def.entities.min == def.entities.max ? box_of(map.entities) : def.entities});
        }
        change.on = enable;
        change.busy = [this] { return game.maps().busy(); };
        change.state = [this](unsigned slot) { return game.maps().state(slot); };
        change.ignored = [this](unsigned slot) { return game.maps().ignored(slot); };
        change.pinned = [this](unsigned slot) { return game.pinned(slot); };
        change.proxy = [this](unsigned slot) { return game.proxy(slot); };
        change.player = [this] { return game.player(); };
        change.request = [this](unsigned slot) {
            game.request(slot);
            trace.debug("SL413 LIVE INTERIOR REQUEST_IPL slot={}", slot);
        };
        change.remove = [this](unsigned slot) {
            game.remove(slot);
            trace.debug("SL413 LIVE INTERIOR REMOVE_IPL slot={}", slot);
        };
        auto id = package.mod_id;
        change.publish = [id](bool value) { set_enabled(id, value); };
        change.now = [] { return static_cast<std::uint64_t>(GetTickCount64()); };
        change.log = [this, id](const std::string& line) { trace("{} mod={}", line, id); };
    }
};
NativeInteriorTransaction::NativeInteriorTransaction(std::uint8_t* image, const LiveInteriorPackage& package,
                                                     bool enable, const Trace& trace) {
    // Before any game state is read: without the armed hook or with a refused package the row is restart-only.
    if (!armed())
        throw std::runtime_error("Restart required: " + package.archive +
                                 ": live interior switching is unavailable (SL493: " + unavailable() + ")");
    if (!package.refusal.empty())
        throw std::runtime_error("Restart required: " + package.archive + ": " + package.refusal);
    impl_ = std::make_unique<Impl>(image, package, enable, trace);
}
NativeInteriorTransaction::~NativeInteriorTransaction() = default;
bool NativeInteriorTransaction::apply() { return impl_->change.apply(); }
bool NativeInteriorTransaction::rollback() { return impl_->change.rollback(); }
std::string NativeInteriorTransaction::stage() const {
    const auto& waiting = impl_->change.waiting;
    if (waiting.empty() || impl_->change.applied) return {};
    auto left =
        impl_->change.deadline > GetTickCount64() ? (impl_->change.deadline - GetTickCount64() + 999) / 1000 : 0;
    return std::format("Waiting: {}. Gives up in {} s without changes.", waiting, left);
}
}  // namespace sandloader::native_interiors
