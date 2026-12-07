// Internal declarations shared by the live map switch translation units.
#pragma once
#include "native_map_transaction.hpp"
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sandloader::native_map_transaction_detail {
// ---- native_map_capability.cpp: archive member classification, planning and refusal checks
std::string leaf_of(std::string_view name);
std::string stem_of(std::string_view name);
enum class MemberKind { map, asset, types, bounds, drainable, manifest, archive, other };
MemberKind member_kind(std::string_view name);
struct ArchiveMember {
    std::string name, digest;
};
struct ArchivePlan {
    std::vector<std::string> maps, assets, types, bounds;
    bool manifest = false;
    std::string refusal;
    bool changed() const { return !maps.empty() || !assets.empty() || !types.empty() || !bounds.empty(); }
};
using MemberRefusal = std::function<std::string(const std::string&)>;
ArchivePlan plan_archive(std::span<const ArchiveMember> current, std::span<const ArchiveMember> next,
                         const MemberRefusal& map_refusal, const MemberRefusal& type_refusal = {},
                         const MemberRefusal& bound_refusal = {});
bool same_archive(std::string_view loaded, std::string_view expected);
std::optional<std::uint16_t> type_slot(std::uint8_t* image, std::uint32_t index);
std::string collision_refusal(const std::string& unavailable, const std::optional<BoundsSlot>& slot,
                              std::span<const std::uint8_t> next, std::optional<std::span<const std::uint8_t>> current);
std::string interior_collision_refusal(std::uint16_t flags, std::size_t copies, std::optional<std::size_t> proxies,
                                       const std::string& interiors_unavailable);

// ---- native_map_switch.cpp: the multi-frame switch state machine
struct MapSlot {
    unsigned local = 0, depth = 0;
    bool ignored = false, resident = false;
};
// A static bounds slot of a rebound archive (or an interior collision copy of one of its MLO sources).
struct BoundSlot {
    unsigned local = 0;
    bool copy = false, ignored = false, resident = false;
};
// Request flags, dependants and placement bits that belong to another owner (native drain mask).
inline constexpr std::uint32_t owned_mask = 0xfbfffc;
// The live switch per package. Operations are injected so tests can drive it without the game.
struct MapSwitch {
    std::function<std::string()> busy;
    std::function<StreamingState(unsigned)> state;
    std::function<bool(unsigned)> ignored, selected;
    std::function<void(unsigned, bool)> set_ignored;
    std::function<void(unsigned)> remove;
    std::function<std::string(unsigned)> owner;  // resident map that must not be removed: reason
    std::function<std::string()> ready;          // optional: interiors still in use (pending, nothing touched)
    std::function<std::string(unsigned)> hold;   // optional: interior slot that must not be removed right now
    std::function<std::string()> retire;         // drain archive members; empty = all idle, else blocker
    std::function<void(bool)> bind;              // all archives: next (true) or previous (false)
    std::function<std::uint64_t()> now;
    std::function<void(const std::string&)> log;
    std::vector<MapSlot> slots;  // deepest first
    // Collisions (phase 7): interior copies first, then the archives' .ybn; empty without live collision support.
    std::vector<BoundSlot> bounds;
    std::function<StreamingState(unsigned)> bound_state;
    std::function<bool(unsigned)> bound_ignored, bound_selected;
    std::function<void(unsigned, bool)> set_bound_ignored;
    std::function<bool(std::span<const unsigned>)> drain_bounds;  // one NativeStreaming::drain pass
    static constexpr unsigned retire_frames = 4;
    static constexpr std::uint64_t unload_timeout = 15000, reload_timeout = 20000, reload_grace = 3000,
                                   pending_timeout = 60000;
    std::string waiting;  // interior blocker while pending
    unsigned phase = 0, frames = 0, clear_stage = 0, revert_phase = 0;
    std::uint64_t deadline = 0, restored_at = 0;
    bool touched = false, bound = false, applied = false, failed = false, reverting = false, restored = false;
    bool bounds_held = false, bounds_seen = false;  // held: SandLoader's collision ignore bits are set
    static bool unloaded(const StreamingState& state) {
        return !(state.flags & 3) && !state.references && !state.resident;
    }
    bool unload(std::string& blocker);
    void suspend();
    void restore();
    void hold_bounds();
    void release_bounds();
    bool drain_collision(std::string& blocker);
    bool clear(unsigned& stage, std::string& blocker);
    bool apply();
    bool rollback();
};
}  // namespace sandloader::native_map_transaction_detail
