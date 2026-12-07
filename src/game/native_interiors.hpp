#pragma once
#include "native_map_data.hpp"
#include "sandloader/live_interiors.hpp"
#include <functional>
#include <memory>
#include <optional>

// Live MLO interiors on the game side (docs/live-interiors.md). New interiors are mounted at every start with script-managed maps and shown/hidden with the game's
// own IPL core (RequestGroup 0x931640 / RemoveGroup 0x931770 plus the composite-entity state 0xC56950, i.e.
// REQUEST_IPL / REMOVE_IPL without their name lookups). Edited stock interiors go through NativeMapTransaction.
namespace sandloader::native_interiors {
// Every function, global and call site the interior engine reads, calls or hooks; empty when all match.
std::string unsupported(std::uint8_t* verified_image);
// Called once by the startup worker before patches are built: checks the guards and hooks the level-init
// return of InteriorProxy_CreateStaticBounds 0xC2E780, which then requests the enabled live-interior maps.
// False (with WARN SL493) keeps today's semantics: disabled interior packs are not mounted, maps not changed.
bool arm(const fs::path& executable, const Discovery&, const Trace&) noexcept;
bool armed();
std::string unavailable();
// The Enabled state the level-init hook applies; switched by the live transaction (game thread).
void set_enabled(std::string_view mod_id, bool enabled);
bool enabled(std::string_view mod_id);

// One interior proxy (CInteriorProxy, pool 0x1442EA618/620/628, 224 bytes).
struct Proxy {
    unsigned index = 0;                    // pool index (= interior location low 16 bits)
    std::uint32_t archetype = 0;           // +212
    std::uint8_t state = 0;                // +40: 0 none, 1 instance linked, 2 populated, 3 with collision
    bool requested = false;                // +30..+37 requester bytes not all 1 (someone wants it loaded)
    bool pinned = false;                   // +28 & 0x400 (PIN_INTERIOR_IN_MEMORY)
    bool disabled = false;                 // +28 & 0x2000 (DisableByMapSlot: its map change set is reverted)
    std::array<float, 3> position{};       // +96
    std::array<float, 4> rotation{};       // +80 (normalised)
    unsigned exit_portals = 0, group = 0;  // +28 & 0x1ff, +43
    int slot = -1;                         // +16 map data slot of the placing map
    map_data::Box entities;                // +112/+128 the placing map's entity extents (frozen)
    std::vector<std::pair<std::uint32_t, std::uint32_t>> sets;  // +192 active entity sets {hash, tint}
};
struct Player {
    std::array<float, 3> position{};
    std::uint32_t location = 0xffffffff;  // fwInteriorLocation; low 16 bits = proxy index, 0xffff outside
};
struct PoolUse {
    unsigned capacity = 0, used = 0;
};
// Empty when the interior of a map may be switched. There is no player-position rule (user decision: switches are
// forced wherever the player is); only when it is to be hidden or replaced (unused) must the proxy be unloaded
// (state 0), unrequested and unpinned, since the game cannot drop an interior that is still in use.
std::string interior_blocker(const std::optional<Proxy>&, const std::optional<Player>&, bool map_pinned,
                             const map_data::Box& entities, bool unused);
// Game-thread view of the interior system. Construct only after unsupported() is empty.
class NativeInteriors {
    std::uint8_t* image_;
    NativeMapData maps_;
    NativeStreaming streaming_;

public:
    explicit NativeInteriors(std::uint8_t* verified_image);
    std::optional<unsigned> slot(std::string_view map_name) const;  // map data slot of <name>.ymap
    std::uint32_t name_hash(unsigned slot) const;                   // def+12
    std::uint32_t flags(unsigned slot) const;                       // def+32
    const NativeMapData& maps() const { return maps_; }
    const NativeStreaming& streaming() const { return streaming_; }
    bool pinned(unsigned slot) const;                 // map box flag 0x20 (interior pin)
    std::optional<Proxy> proxy(unsigned slot) const;  // FindByMapSlot 0xC39930
    std::vector<Proxy> proxies() const;               // every proxy in the pool
    // interior_blocker for the proxy of a map slot (unused: the interior must not be loaded).
    std::string blocker(unsigned slot, const map_data::Box& entities, bool unused) const;
    PoolUse pool() const;
    std::optional<Player> player() const;
    // REQUEST_IPL / REMOVE_IPL core for one map data slot (no RequestObject, no render flush).
    void request(unsigned slot) const;
    void remove(unsigned slot) const;
    // Entity-set list of a proxy (Activate 0xC6EF10 / Deactivate 0xC70BE0; tint written like SET_TINT).
    void activate_set(unsigned slot, std::uint32_t set, std::uint32_t tint) const;
    void deactivate_set(unsigned slot, std::uint32_t set) const;
    // Why the files of a live-interior package are not exactly the ones the game registered, or empty: every
    // streamable member is registered from an archive, shadows no earlier registration (streaming override map
    // +344: a stock or other-DLC file of the same name) and no archetype name is registered by another type file.
    std::string ownership(const LiveInteriorPackage&) const;
    // Streaming manager override map (+344): whether a later (overlay) archive took this streaming index over.
    bool overridden(std::uint32_t streaming_index) const;
    // The native archive that serves a streaming index now (handle >> 16, indirect handles resolved); 0 if none.
    std::uint32_t archive(std::uint32_t streaming_index) const;
};

// The live on/off of one package, operations injected so tests drive it without the game.
struct InteriorSwitch {
    struct Map {
        unsigned slot = 0;
        std::uint32_t hash = 0;
        bool interior = false;
        map_data::Box entities;
    };
    std::vector<Map> maps;  // parents first
    bool on = false;        // target state
    std::function<std::string()> busy;
    std::function<StreamingState(unsigned)> state;
    std::function<bool(unsigned)> ignored, pinned;
    std::function<std::optional<Proxy>(unsigned)> proxy;
    std::function<std::optional<Player>()> player;
    std::function<void(unsigned)> request, remove;  // REQUEST_IPL / REMOVE_IPL core
    std::function<void(bool)> publish;              // level-init hook state follows the game
    std::function<std::uint64_t()> now;
    std::function<void(const std::string&)> log;
    // Pending requests give up after pending_timeout without changes.
    static constexpr std::uint64_t pending_timeout = 60000, unload_timeout = 10000;
    unsigned phase = 0;
    std::uint64_t deadline = 0;
    bool touched = false, applied = false, failed = false, reverting = false, restored = false;
    std::string waiting;  // current blocker while pending
    // Empty when the switch may run now; otherwise what the player or game must do first.
    std::string blocker() const;
    bool apply();
    bool rollback();
};
// Builds the switch for a package against the running game; throws "Restart required: ..." when the game does
// not hold the package exactly as classified (missing slot or proxy, foreign files, full proxy pool).
class NativeInteriorTransaction {
    struct Impl;
    std::unique_ptr<Impl> impl_;

public:
    NativeInteriorTransaction(std::uint8_t* verified_image, const LiveInteriorPackage&, bool enable, const Trace&);
    ~NativeInteriorTransaction();
    bool apply();
    bool rollback();
    // "Waiting: ..." while a request is pending, else empty.
    std::string stage() const;
};
}  // namespace sandloader::native_interiors
