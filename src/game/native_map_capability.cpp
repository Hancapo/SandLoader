// Live map switch eligibility: archive member classification and planning, refusal checks, NativeMapCapability.
#include "native_map_transaction_internal.hpp"
#include "native_archive.hpp"
#include "native_interiors.hpp"
#include "sandloader/rpf.hpp"
#include <format>
#include <map>

namespace sandloader::native_map_transaction_detail {
namespace {
std::string extension_of(std::string_view name) {
    auto slash = name.find_last_of('/');
    auto leaf = slash == std::string_view::npos ? name : name.substr(slash + 1);
    auto dot = leaf.find_last_of('.');
    return dot == std::string_view::npos ? std::string{} : lower_ascii(leaf.substr(dot));
}
}  // namespace
std::string leaf_of(std::string_view name) {
    auto slash = name.find_last_of('/');
    return std::string(slash == std::string_view::npos ? name : name.substr(slash + 1));
}
std::string stem_of(std::string_view name) {
    auto leaf = leaf_of(name);
    auto dot = leaf.find_last_of('.');
    return dot == std::string::npos ? leaf : leaf.substr(0, dot);
}
MemberKind member_kind(std::string_view name) {
    auto extension = extension_of(name);
    if (lower_ascii(leaf_of(name)) == "_manifest.ymf") return MemberKind::manifest;
    if (extension == ".ymap") return MemberKind::map;
    if (extension == ".ytd" || extension == ".ydr" || extension == ".ydd") return MemberKind::asset;
    if (extension == ".ytyp") return MemberKind::types;
    // Collisions (including hi@ variants and interior MLO collisions): ignored, drained and rebound (phase 7).
    if (extension == ".ybn") return MemberKind::bounds;
    // Unchanged fragments retire like drawables once their entities are gone.
    if (extension == ".yft") return MemberKind::drainable;
    if (extension == ".rpf") return MemberKind::archive;
    return MemberKind::other;
}
// Compares the current and next standalone exports of one archive. Only existing simple maps (and
// existing interiors with the same instance), their assets, streamed YTYPs keeping their
// archetypes and existing collisions keeping their slot's box and class may change; the file
// set and any manifest must stay the same.
ArchivePlan plan_archive(std::span<const ArchiveMember> current, std::span<const ArchiveMember> next,
                         const MemberRefusal& map_refusal, const MemberRefusal& type_refusal,
                         const MemberRefusal& bound_refusal) {
    ArchivePlan plan;
    std::map<std::string, std::string> before, after;
    for (const auto& member : current) before[member.name] = member.digest;
    for (const auto& member : next) after[member.name] = member.digest;
    auto refuse = [&](const std::string& name, std::string why) {
        plan.refusal = name + ": " + why;
        return plan;
    };
    for (const auto& [name, digest] : after)
        if (!before.contains(name))
            return refuse(name, member_kind(name) == MemberKind::bounds
                                    ? "adds a collision file to the archive; new collisions switch only after a restart"
                                    : "adds a file to the archive; new maps and assets switch only after a restart");
    for (const auto& [name, digest] : before) {
        auto kind = member_kind(name);
        if (kind == MemberKind::archive) return refuse(name, "archive contains nested archives");
        auto found = after.find(name);
        if (found == after.end())
            return refuse(
                name, kind == MemberKind::bounds
                          ? "removes a collision file from the archive; removed collisions switch only after a restart"
                          : "removes a file from the archive");
        if (kind == MemberKind::manifest) {
            if (found->second != digest)
                return refuse(name, "_manifest.ymf changes; manifest data switches only after a restart");
            plan.manifest = true;
            continue;
        }
        if (found->second == digest) continue;
        if (kind == MemberKind::map) {
            if (auto why = map_refusal(name); !why.empty()) return refuse(name, why);
            plan.maps.push_back(name);
        } else if (kind == MemberKind::asset)
            plan.assets.push_back(name);
        else if (kind == MemberKind::types && type_refusal) {
            if (auto why = type_refusal(name); !why.empty()) return refuse(name, why);
            plan.types.push_back(name);
        } else if (kind == MemberKind::bounds && bound_refusal) {
            if (auto why = bound_refusal(name); !why.empty()) return refuse(name, why);
            plan.bounds.push_back(name);
        } else
            return refuse(name, std::format("{} files switch only after a restart",
                                            extension_of(name).empty() ? "these" : extension_of(name)));
    }
    return plan;
}
namespace {
// The live proxy as the "current" file: the instance and extents the game froze at def init.
map_data::Header proxy_header(const native_interiors::Proxy& proxy) {
    map_data::Header header;
    map_data::MloInstance instance;
    instance.archetype = proxy.archetype;
    instance.position = proxy.position;
    instance.rotation = proxy.rotation;
    instance.exit_portals = proxy.exit_portals;
    instance.group = proxy.group;
    header.mlos.push_back(instance);
    header.mlo_instances = 1;
    header.entities = proxy.entities;
    return header;
}
Bytes file_bytes(const Override& file) {
    if (file.generated) return *file.generated;
    return read_loose(file.disk_path);
}
}  // namespace
// The packfile may record its full game-relative path or only a path relative to its parent
// archive; NativeArchiveChange later verifies every registered entry against the snapshot TOC.
bool same_archive(std::string_view loaded, std::string_view expected) {
    auto a = normalize_hook_path(loaded), b = normalize_hook_path(expected);
    return a == b || (!a.empty() && b.ends_with("/" + a));
}
// MapTypes store 0x143ED6620 slot of a streaming index (slot +16 flags: 0x10 permanent).
std::optional<std::uint16_t> type_slot(std::uint8_t* image, std::uint32_t index) {
    auto first = *reinterpret_cast<unsigned*>(image + 0x3ed6620 + 8);
    if (index < first || index - first > 0xfff) return std::nullopt;
    return static_cast<std::uint16_t>(index - first);
}
// Why a changed .ybn cannot switch live (completing "Restart required: <file>: "), or empty. next/current are the
// archive members as the game would read them: package members are converted (Legacy -> Enhanced) by the build, and
// a Legacy file used as it is reads the same (map_data::read_bounds). Without current only the slot is checked.
std::string collision_refusal(const std::string& unavailable, const std::optional<BoundsSlot>& slot,
                              std::span<const std::uint8_t> next,
                              std::optional<std::span<const std::uint8_t>> current) {
    if (!unavailable.empty()) return "live collision switching is unavailable (SL438: " + unavailable + ")";
    if (!slot) return "the collision file is not registered in the static bounds store";
    if (slot->flags & bounds_copy) return "the slot is an interior collision copy, not a collision file";
    map_data::Bounds after, before;
    try {
        after = map_data::read_bounds(next);
    } catch (const std::exception& e) { return std::string("the collision file cannot be read: ") + e.what(); }
    if (current) {
        try {
            before = map_data::read_bounds(*current);
        } catch (const std::exception& e) {
            return std::string("the collision file it replaces cannot be read: ") + e.what();
        }
    }
    return map_data::bounds_refusal(after, current ? &before : nullptr, slot->extents);
}
// Interior collision (MLO source, flag 0x4000): its copies (_Proxy_N, _hi@Proxy_N) were made at level init and are
// reused; an interior without copies would need new ones. proxies: interiors using the collision (nullopt: unknown).
std::string interior_collision_refusal(std::uint16_t flags, std::size_t copies, std::optional<std::size_t> proxies,
                                       const std::string& interiors_unavailable) {
    if (flags & bounds_source) {
        if (!interiors_unavailable.empty())
            return "live interior switching is unavailable (SL493: " + interiors_unavailable + ")";
        if (!copies)
            return "the interior collision has no interior copies in the game (new interior copies need a restart)";
        if (proxies && !*proxies) return "the interior that uses this collision cannot be identified";
        return {};
    }
    if (proxies && *proxies)
        return "the collision belongs to an interior the game made no collision copies for (new interior copies need a "
               "restart)";
    return {};
}
}  // namespace sandloader::native_map_transaction_detail

namespace sandloader {
using namespace native_map_transaction_detail;
bool live_map_file(std::string_view path) {
    auto kind = member_kind(path);
    return kind == MemberKind::map || kind == MemberKind::asset || kind == MemberKind::types ||
           kind == MemberKind::bounds;
}
NativeMapCapability::NativeMapCapability(std::uint8_t* image, const NativeMounts& mounts)
    : image_(image),
      mounts_(mounts),
      maps_(image),
      streaming_(image),
      interiors_unavailable_(native_interiors::unsupported(image)),
      bounds_unavailable_(NativeBounds::unsupported(image)) {}
std::string NativeMapCapability::refusal(const Override& file) const {
    // One unreadable game file must not stop the whole capability profile.
    try {
        return inspect(file);
    } catch (const std::exception& e) { return std::string("the game file cannot be inspected: ") + e.what(); }
}
std::string NativeMapCapability::inspect(const Override& file) const {
    if (!live_map_file(file.relative_path)) return "not a map file";
    if (file.archive_path.empty() || file.inner_path.empty())
        return "map files outside a game archive switch only after a restart";
    auto kind = member_kind(file.relative_path);
    auto binding = streaming_.file(leaf_of(normalize_hook_path(file.inner_path)));
    if (!binding.supported) return "the game has no streaming module for this file type";
    if (binding.index == UINT32_MAX)
        return kind == MemberKind::bounds ? "adds a new collision file; new collisions switch only after a restart"
                                          : "adds a new file; new maps and assets switch only after a restart";
    auto state = streaming_.inspect(binding.index);
    if (!state.handle || state.handle == UINT32_MAX || (state.handle & 0xc0000000))
        return "the game file has no direct archive registration";
    auto archive = static_cast<std::uint16_t>(state.handle >> 16);
    auto loaded_from = mounts_.archive_path(NativeArchiveChange::packfile(image_, archive));
    if (!same_archive(loaded_from, file.archive_path)) return "the game loads this file from " + loaded_from;
    if (auto reason = NativeArchiveChange::unsupported(image_, archive); !reason.empty()) return reason;
    if (kind == MemberKind::bounds) {
        // The mod's own file (a Legacy one reads like its conversion); the transaction re-checks the built member.
        std::optional<BoundsSlot> slot;
        std::size_t copies = 0;
        if (bounds_unavailable_.empty()) {
            NativeBounds bounds(image_);
            if (auto local = bounds.local(binding.index)) {
                slot = bounds.slot(*local);
                if (slot->flags & bounds_source) copies = bounds.copies(*local).size();
            }
        }
        Bytes bytes;
        try {
            bytes = file_bytes(file);
        } catch (const std::exception& e) { return std::string("the collision file cannot be read: ") + e.what(); }
        if (auto why = collision_refusal(bounds_unavailable_, slot, bytes, std::nullopt); !why.empty()) return why;
        return interior_collision_refusal(slot->flags, copies, std::nullopt, interiors_unavailable_);
    }
    if (kind == MemberKind::types) {
        auto owner = type_slot(image_, binding.index);
        if (!owner) return "the type file is not a map types slot";
        if (streaming_.map_type(*owner).flags & 0x10)
            return "permanent YTYP (registered at startup); its archetypes cannot be replaced live";
        // Archetype names and interior exit portals are compared between both generations by the transaction.
        return {};
    }
    if (kind != MemberKind::map) return {};
    auto local = maps_.local(binding.index);
    if (!local) return "the map is not registered in the map data store";
    auto def = maps_.definition(*local);
    if (def.content_flags & 8) {
        // An existing interior: the replacement must keep the instance its proxy froze (case ii-b).
        if (!interiors_unavailable_.empty())
            return "live interior switching is unavailable (SL493: " + interiors_unavailable_ + ")";
        map_data::Header header;
        try {
            header = map_data::read(file_bytes(file));
        } catch (const std::exception& e) { return std::string("map header cannot be read: ") + e.what(); }
        native_interiors::NativeInteriors interiors(image_);
        auto proxy = interiors.proxy(*local);
        if (!proxy) return "the interior map has no interior proxy in the game";
        auto current = proxy_header(*proxy);
        return map_data::switch_refusal(def, header, &current);
    }
    if (auto reason = map_data::definition_refusal(def); !reason.empty()) return reason;
    try {
        return map_data::switch_refusal(def, map_data::read(file_bytes(file)));
    } catch (const std::exception& e) { return std::string("map header cannot be read: ") + e.what(); }
}
}  // namespace sandloader
