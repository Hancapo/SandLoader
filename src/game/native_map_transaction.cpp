#include "native_map_transaction.hpp"
#include "native_map_transaction_internal.hpp"
#include "native_archive.hpp"
#include "native_interiors.hpp"
#include "core/native_ui.hpp"
#include "live_files.hpp"
#include "sandloader/rpf.hpp"
#include <windows.h>
#include <algorithm>
#include <array>
#include <format>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>

namespace sandloader {
using namespace native_map_transaction_detail;
namespace {
// Standalone snapshot reader: one entry at a time so large archives are never held twice.
class SnapshotArchive {
    ArchiveFile file_;
    Toc toc_;
    const Crypto& crypto_;

public:
    std::vector<std::pair<std::string, std::size_t>> files;
    SnapshotArchive(const fs::path& path, const Crypto& crypto)
        : file_(path), toc_(read_toc(file_, 0, &crypto)), crypto_(crypto) {
        auto paths = toc_.paths();
        for (std::size_t i = 1; i < paths.size(); ++i)
            if (toc_.entries[i].kind != EntryKind::directory && !paths[i].empty())
                files.emplace_back(normalize_hook_path(paths[i]), i);
    }
    Bytes read(std::size_t index) {
        const auto& entry = toc_.entries.at(index);
        if (entry.kind == EntryKind::binary) return read_binary(file_, toc_, index, 0, &crypto_);
        auto header = file_.read(entry.offset(), 16);
        return file_.read(entry.offset(), static_cast<std::size_t>(stored_length(entry, header)));
    }
    Bytes read(std::string_view name) {
        for (const auto& [path, index] : files)
            if (path == name) return read(index);
        throw std::runtime_error("archive snapshot lacks " + std::string(name));
    }
    std::vector<ArchiveMember> members() {
        std::vector<ArchiveMember> result;
        for (const auto& [path, index] : files) result.push_back({path, native_ui::sha256(read(index))});
        return result;
    }
};
// interior: an existing interior map whose removal waits for its interior to be unused (MapSwitch::hold).
std::string loaded_owner(const map_data::Definition& def, bool interior = false) {
    if (def.flags & 0x100) return "is a script-managed IPL map";
    if ((def.flags & 0x200) && !interior) return "belongs to an interior list";
    if (def.flags & 0x4000) return "is a special (flags&2) map";
    if (def.swapped) return "is part of an IPL swap";
    if ((def.content_flags & 0x8) && !interior) return "places interiors";
    return {};
}
bool restart_only_text(std::string_view text) { return text.starts_with("Restart required: "); }
}  // namespace
struct NativeMapTransaction::Impl {
    struct Archive {
        std::string path;
        std::uint16_t id = 0;
        unsigned header = 0;
        std::vector<unsigned> drainable, fixed;
        std::map<unsigned, std::string> names;
        std::unique_ptr<NativeArchiveChange> change;
    };
    // Default entity sets of a replaced interior map: removals must be taken off the proxy (case ii-b plus
    // entity-set-only edits); additions are appended by the game when the new instance is created.
    struct SetChange {
        std::vector<std::uint32_t> removed, added;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> taken;  // removed sets that were active {hash, tint}
        std::vector<std::uint32_t> given;                            // added sets SandLoader activated
    };
    std::uint8_t* image;
    NativeMapData maps;
    NativeStreaming streaming;
    Trace trace;
    std::vector<Archive> archives;
    std::unique_ptr<native_interiors::NativeInteriors> interiors;
    std::map<unsigned, map_data::Box> interior_slots;  // map slot -> entity extents (players kept away)
    std::map<unsigned, SetChange> sets;
    // Phase 7: the StaticBounds view (null when its guards differ: SL438, .ybn then wait-only as before), the archives'
    // collision slots, the interior copies of their MLO sources and the interiors those copies belong to.
    std::unique_ptr<NativeBounds> collision;
    std::string collision_unavailable;
    std::optional<std::string> interiors_reason;
    std::vector<unsigned> bound_members;
    std::set<unsigned> bound_copies;
    std::map<unsigned, map_data::Box> collision_interiors;  // placing map slot -> entity extents
    MapSwitch change;
    const std::string& interiors_unavailable() {
        if (!interiors_reason) interiors_reason = native_interiors::unsupported(image);
        return *interiors_reason;
    }
    // Interiors whose MLO archetype uses this collision: named like the archetype, or listed for it in the archive's
    // _manifest.ymf Interiors (hi@ collisions); nullopt while live interiors are unavailable.
    std::optional<std::vector<native_interiors::Proxy>>
    collision_proxies(const std::string& path, const std::string& name, const map_data::Manifest* manifest) {
        if (!interiors_unavailable().empty()) return std::nullopt;
        auto hash = map_data::name_hash(stem_of(name));
        std::set<std::uint32_t> archetypes{hash};
        if (manifest)
            for (const auto& group : manifest->interiors)
                if (std::find(group.bounds.begin(), group.bounds.end(), hash) != group.bounds.end())
                    archetypes.insert(group.name);
        std::vector<native_interiors::Proxy> result;
        for (auto& proxy : interior_view(path).proxies())
            if (archetypes.contains(proxy.archetype)) result.push_back(std::move(proxy));
        return result;
    }
    std::string retire() {
        for (auto& archive : archives) {
            for (auto index : archive.fixed)
                if (!streaming.inspect(index).unloaded())
                    return archive.path + "/" + archive.names[index] + " is still loaded";
            if (!streaming.drain(archive.drainable))
                for (auto index : archive.drainable)
                    if (!streaming.inspect(index).unloaded())
                        return archive.path + "/" + archive.names[index] + " is still in use";
            auto header = streaming.inspect(archive.header);
            if ((header.flags & 3) > 1 || (header.flags & owned_mask))
                return archive.path + " has pending archive requests";
        }
        return {};
    }
    // The interiors are unloaded (proxy state 0) while the archives are rebound: edit their entity-set lists.
    void apply_sets(bool next) {
        for (auto& [slot, set] : sets) {
            auto proxy = interiors->proxy(slot);
            if (!proxy) throw std::runtime_error(std::format("map slot {} lost its interior proxy", slot));
            auto active = [&](std::uint32_t hash) {
                return std::find_if(proxy->sets.begin(), proxy->sets.end(),
                                    [&](const auto& entry) { return entry.first == hash; });
            };
            if (next) {
                set.taken.clear();
                set.given.clear();
                for (auto hash : set.removed)
                    if (auto found = active(hash); found != proxy->sets.end()) {
                        set.taken.push_back(*found);
                        interiors->deactivate_set(slot, hash);
                    }
                for (auto hash : set.added)
                    if (active(hash) == proxy->sets.end()) {
                        set.given.push_back(hash);
                        interiors->activate_set(slot, hash, 0);
                    }
            } else {
                for (auto hash : set.given) interiors->deactivate_set(slot, hash);
                for (auto [hash, tint] : set.taken) interiors->activate_set(slot, hash, tint);
            }
            if (!set.taken.empty() || !set.given.empty())
                trace("SL416 LIVE INTERIOR map slot {} entity sets {}: {} removed, {} added", slot,
                      next ? "switched" : "restored", set.taken.size(), set.given.size());
        }
    }
    void bind(bool next) {
        std::size_t done = 0;
        try {
            for (; done < archives.size(); ++done) {
                if (next)
                    archives[done].change->commit();
                else
                    archives[done].change->rollback();
                trace("SL403 LIVE MAP archive {} bound to the {} generation", archives[done].path,
                      next ? "next" : "previous");
            }
            if (!sets.empty()) apply_sets(next);
        } catch (...) {
            if (next)
                while (done) try {
                        archives[--done].change->rollback();
                    } catch (...) {}
            throw;
        }
    }
    native_interiors::NativeInteriors& interior_view(const std::string& path) {
        if (!interiors) {
            if (auto reason = native_interiors::unsupported(image); !reason.empty())
                throw std::runtime_error("Restart required: " + path +
                                         ": live interior switching is unavailable (SL493: " + reason + ")");
            interiors = std::make_unique<native_interiors::NativeInteriors>(image);
        }
        return *interiors;
    }
    Impl(std::uint8_t* base, const NativeMounts& mounts, PackageReader& current, PackageReader& next,
         std::span<const Override> files, const Crypto& crypto, const Trace& sink)
        : image(base), maps(base), streaming(base), trace(sink) {
        collision_unavailable = NativeBounds::unsupported(image);
        if (collision_unavailable.empty()) collision = std::make_unique<NativeBounds>(image);
        std::map<std::string, std::vector<const Override*>> grouped;
        for (const auto& file : files)
            if (live_map_file(file.relative_path)) grouped[normalize_hook_path(file.archive_path)].push_back(&file);
        std::set<unsigned> slots;
        for (const auto& [path, members] : grouped) {
            Archive archive{path};
            std::optional<std::uint16_t> id;
            for (auto file : members) {
                auto binding = streaming.file(leaf_of(normalize_hook_path(file->inner_path)));
                if (!binding.supported || binding.index == UINT32_MAX)
                    throw std::runtime_error("Restart required: " + file->relative_path +
                                             ": adds a new file; new maps and assets switch only after a restart");
                auto handle = streaming.inspect(binding.index).handle;
                if (!handle || handle == UINT32_MAX || (handle & 0xc0000000))
                    throw std::runtime_error("map file has no direct archive registration: " + file->relative_path);
                if (id && *id != (handle >> 16))
                    throw std::runtime_error("map files of one archive resolve to different native archives: " + path);
                id = static_cast<std::uint16_t>(handle >> 16);
            }
            archive.id = *id;
            if (auto loaded = mounts.archive_path(NativeArchiveChange::packfile(image, archive.id));
                !same_archive(loaded, path))
                throw std::runtime_error("Restart required: " + path + ": the game loads these files from " + loaded);
            if (auto reason = NativeArchiveChange::unsupported(image, archive.id); !reason.empty())
                throw std::runtime_error("Restart required: " + path + ": " + reason);
            const std::array paths{path};
            auto before = current.read_first(paths), after = next.read_first(paths);
            if (!before || !after) throw std::runtime_error("map archive is absent from a package generation: " + path);
            auto old_snapshot = live_files::archive_snapshot(path, before->bytes);
            auto new_snapshot = live_files::archive_snapshot(path, after->bytes);
            before.reset();
            after.reset();
            SnapshotArchive old_archive(old_snapshot, crypto), new_archive(new_snapshot, crypto);
            std::set<std::uint32_t> mlo_archetypes;
            // The retained (byte-identical) manifest: hi@ interior collisions are listed under their MLO archetype.
            std::optional<map_data::Manifest> manifest;
            bool manifest_read = false;
            auto archive_manifest = [&]() -> const map_data::Manifest* {
                if (!manifest_read) {
                    manifest_read = true;
                    for (const auto& [member, entry] : old_archive.files)
                        if (lower_ascii(leaf_of(member)) == "_manifest.ymf") {
                            try {
                                manifest = map_data::read_manifest(old_archive.read(entry));
                            } catch (const std::exception& e) {
                                trace("LIVE COLLISION archive {} manifest cannot be read: {}", path, e.what());
                            }
                            break;
                        }
                }
                return manifest ? &*manifest : nullptr;
            };
            auto plan = plan_archive(
                old_archive.members(), new_archive.members(),
                [&](const std::string& name) {
                    auto binding = streaming.file(leaf_of(name));
                    auto local = binding.index == UINT32_MAX ? std::nullopt : maps.local(binding.index);
                    if (!local) return std::string("the map is not registered in the map data store");
                    try {
                        auto def = maps.definition(*local);
                        auto header = map_data::read(new_archive.read(name));
                        if (!(def.content_flags & 8)) return map_data::switch_refusal(def, header);
                        // Existing interior (ii-b): same instance as the mounted file, which the live proxy must match.
                        auto previous = map_data::read(old_archive.read(name));
                        auto& view = interior_view(path);
                        auto proxy = view.proxy(*local);
                        if (!proxy) return std::string("the interior map has no interior proxy in the game");
                        if (previous.mlos.size() != 1 || proxy->archetype != previous.mlos.front().archetype)
                            return std::string("the mounted interior map does not match its proxy");
                        if (auto why = map_data::switch_refusal(def, header, &previous); !why.empty()) return why;
                        SetChange set;
                        const auto& a = previous.mlos.front().default_sets;
                        const auto& b = header.mlos.front().default_sets;
                        for (auto hash : a)
                            if (std::find(b.begin(), b.end(), hash) == b.end()) set.removed.push_back(hash);
                        for (auto hash : b)
                            if (std::find(a.begin(), a.end(), hash) == a.end()) set.added.push_back(hash);
                        if (!set.removed.empty() || !set.added.empty()) sets[*local] = std::move(set);
                        return std::string();
                    } catch (const std::exception& e) {
                        if (restart_only_text(e.what())) throw;
                        return std::string("map header cannot be read: ") + e.what();
                    }
                },
                [&](const std::string& name) {
                    // Streamed YTYP (ii-a): every map instantiating its archetypes is unloaded first, then it is drained.
                    auto binding = streaming.file(leaf_of(name));
                    auto owner = binding.index == UINT32_MAX ? std::nullopt : type_slot(image, binding.index);
                    if (!owner) return std::string("the type file is not registered in the map types store");
                    if (streaming.map_type(*owner).flags & 0x10)
                        return std::string(
                            "permanent YTYP (registered at startup); its archetypes cannot be replaced live");
                    try {
                        auto before_types = map_data::read_types(old_archive.read(name)),
                             after_types = map_data::read_types(new_archive.read(name));
                        if (auto why = map_data::types_refusal(before_types, after_types); !why.empty()) return why;
                        for (const auto& a : before_types.archetypes)
                            if (a.mlo) mlo_archetypes.insert(a.name);
                    } catch (const std::exception& e) { return std::string("type file cannot be read: ") + e.what(); }
                    return std::string();
                },
                [&](const std::string& name) {
                    // Changed collision (phase 7): the built next member (converted when it was Legacy) against its slot.
                    auto binding = streaming.file(leaf_of(name));
                    std::optional<unsigned> local;
                    std::optional<BoundsSlot> slot;
                    try {
                        if (collision && binding.supported && binding.index != UINT32_MAX)
                            local = collision->local(binding.index);
                        if (local) slot = collision->slot(*local);
                        auto after_bytes = new_archive.read(name), before_bytes = old_archive.read(name);
                        if (auto why = collision_refusal(collision_unavailable, slot, after_bytes,
                                                         std::span<const std::uint8_t>(before_bytes));
                            !why.empty())
                            return why;
                        auto copies = (slot->flags & bounds_source) ? collision->copies(*local).size() : 0;
                        auto proxies = collision_proxies(path, name, archive_manifest());
                        return interior_collision_refusal(
                            slot->flags, copies, proxies ? std::optional<std::size_t>(proxies->size()) : std::nullopt,
                            interiors_unavailable());
                    } catch (const std::exception& e) {
                        if (restart_only_text(e.what())) throw;
                        return std::string("the collision file cannot be inspected: ") + e.what();
                    }
                });
            if (!plan.refusal.empty()) throw std::runtime_error("Restart required: " + path + "/" + plan.refusal);
            if (!plan.changed()) {
                trace("LIVE MAP archive {} is identical in both generations; not rebound", path);
                continue;
            }
            unsigned collisions = 0, sources = 0;
            for (const auto& [name, entry] : old_archive.files) {
                (void)entry;
                auto kind = member_kind(name);
                if (kind == MemberKind::manifest) continue;
                auto binding = streaming.file(leaf_of(name));
                if (!binding.supported || binding.index == UINT32_MAX) continue;
                archive.names[binding.index] = name;
                if (kind == MemberKind::map) {
                    auto local = maps.local(binding.index);
                    if (!local) throw std::runtime_error("archive map is not a map data slot: " + name);
                    slots.insert(*local);
                    for (auto child : maps.descendants(*local)) slots.insert(child);
                } else if (kind == MemberKind::asset || kind == MemberKind::drainable)
                    archive.drainable.push_back(binding.index);
                else if (kind == MemberKind::types) {
                    // Streamed type files retire once their dependants are gone; permanent ones never unload.
                    auto owner = type_slot(image, binding.index);
                    if (owner && !(streaming.map_type(*owner).flags & 0x10)) {
                        archive.drainable.push_back(binding.index);
                        // Maps of any archive that depend on it (manifest) must unload before it can.
                        for (auto dependant : maps.dependants(*owner)) {
                            slots.insert(dependant);
                            for (auto child : maps.descendants(dependant)) slots.insert(child);
                        }
                    } else
                        archive.fixed.push_back(binding.index);
                } else if (kind == MemberKind::bounds && collision && collision->local(binding.index)) {
                    // Every collision of the archive (changed or not) is ignored and drained, never only waited for.
                    auto local = *collision->local(binding.index);
                    bound_members.push_back(local);
                    ++collisions;
                    if (collision->slot(local).flags & bounds_source) {
                        // MLO source: its copies depend on it; their interiors must be unused (copies requested 0x40).
                        ++sources;
                        for (auto copy : collision->copies(local)) bound_copies.insert(copy);
                        if (auto proxies = collision_proxies(path, name, archive_manifest()))
                            for (const auto& proxy : *proxies)
                                if (proxy.slot >= 0)
                                    collision_interiors.try_emplace(static_cast<unsigned>(proxy.slot), proxy.entities);
                    }
                }
                // Without live collision support (SL438) a .ybn is only waited for, as before phase 7.
                else
                    archive.fixed.push_back(binding.index);
            }
            if (collisions)
                trace("SL431 LIVE COLLISION archive {} collisions={} changed={} interior_sources={}; drained after its "
                      "maps",
                      path, collisions, plan.bounds.size(), sources);
            // Interiors whose MLO archetype a changed YTYP defines: their placing maps unload too.
            if (!mlo_archetypes.empty())
                for (const auto& proxy : interior_view(path).proxies())
                    if (mlo_archetypes.contains(proxy.archetype) && proxy.slot >= 0) {
                        auto local = static_cast<unsigned>(proxy.slot);
                        slots.insert(local);
                        for (auto child : maps.descendants(local)) slots.insert(child);
                    }
            archive.header = *reinterpret_cast<unsigned*>(image + 0x42f9c28) + archive.id;
            archive.change = std::make_unique<NativeArchiveChange>(image, archive.id, old_snapshot, new_snapshot,
                                                                   crypto, plan.manifest);
            trace("SL402 LIVE MAP archive {} id={} maps={} assets={} types={} collisions={} members={} manifest={}",
                  path, archive.id, plan.maps.size(), plan.assets.size(), plan.types.size(), plan.bounds.size(),
                  old_archive.files.size(), plan.manifest ? "retained" : "none");
            archives.push_back(std::move(archive));
        }
        // Every unloaded map that places an interior waits until nobody uses it (interior conditions, case ii).
        for (auto local : slots) {
            auto def = maps.definition(local);
            if (!(def.content_flags & 8)) continue;
            auto& view = interior_view("interior map slot " + std::to_string(local));
            if (view.proxy(local)) interior_slots[local] = def.entities;
        }
        if (!interior_slots.empty())
            trace("SL416 LIVE INTERIOR map switch unloads {} interiors; waits until they are unused",
                  interior_slots.size());
        // Interiors whose collision copies must unload: the same "unused" wait, nothing is touched before.
        for (const auto& [local, box] : collision_interiors) interior_slots.try_emplace(local, box);
        if (!bound_copies.empty() || !collision_interiors.empty())
            trace("SL431 LIVE COLLISION {} interior collision copies; the switch waits until {} interiors are unused",
                  bound_copies.size(), collision_interiors.size());
        for (auto copy : bound_copies) change.bounds.push_back({copy, true});
        for (auto local : bound_members) change.bounds.push_back({local, false});
        if (!change.bounds.empty()) {
            change.bound_state = [this](unsigned local) { return collision->state(local); };
            change.bound_ignored = [this](unsigned local) { return collision->ignored(local); };
            change.bound_selected = [this](unsigned local) { return collision->selected(local); };
            change.set_bound_ignored = [this](unsigned local, bool value) { collision->set_ignored(local, value); };
            change.drain_bounds = [this](std::span<const unsigned> locals) { return collision->drain(locals); };
        }
        for (auto local : slots) change.slots.push_back({local, maps.depth(local)});
        std::stable_sort(change.slots.begin(), change.slots.end(),
                         [](const MapSlot& a, const MapSlot& b) { return a.depth > b.depth; });
        change.busy = [this] { return maps.busy(); };
        change.state = [this](unsigned local) { return maps.state(local); };
        change.ignored = [this](unsigned local) { return maps.ignored(local); };
        change.selected = [this](unsigned local) { return maps.selected(local); };
        change.set_ignored = [this](unsigned local, bool value) { maps.set_ignored(local, value); };
        change.remove = [this](unsigned local) {
            // Loaded: SafeRemove drops the loader reference. Requested/loading: native cancellation.
            if ((maps.state(local).flags & 3) == 1)
                maps.remove(local);
            else {
                const std::array index{maps.first() + local};
                streaming.drain(index);
            }
        };
        change.owner = [this](unsigned local) {
            return loaded_owner(maps.definition(local), interior_slots.contains(local));
        };
        if (!interior_slots.empty()) {
            change.ready = [this] {
                for (const auto& [local, box] : interior_slots)
                    if (auto why = interiors->blocker(local, box, true); !why.empty()) return why;
                return std::string();
            };
            change.hold = [this](unsigned local) {
                auto found = interior_slots.find(local);
                return found == interior_slots.end() ? std::string() : interiors->blocker(local, found->second, true);
            };
        }
        change.retire = [this] { return retire(); };
        change.bind = [this](bool next) { bind(next); };
        change.now = [] { return static_cast<std::uint64_t>(GetTickCount64()); };
        change.log = [this](const std::string& line) { trace("{}", line); };
        if (archives.empty()) {
            change.touched = false;
            change.applied = true;
        }
    }
};
NativeMapTransaction::NativeMapTransaction(std::uint8_t* image, const NativeMounts& mounts, PackageReader& current,
                                           PackageReader& next, std::span<const Override> files, const Crypto& crypto,
                                           const Trace& trace)
    : impl_(std::make_unique<Impl>(image, mounts, current, next, files, crypto, trace)) {}
NativeMapTransaction::~NativeMapTransaction() = default;
bool NativeMapTransaction::apply() { return impl_->change.apply(); }
bool NativeMapTransaction::rollback() { return impl_->change.rollback(); }
std::string NativeMapTransaction::stage() const {
    const auto& waiting = impl_->change.waiting;
    if (waiting.empty() || impl_->change.touched) return {};
    return "Waiting: " + waiting + ". Gives up after 60 s without changes.";
}
}  // namespace sandloader
