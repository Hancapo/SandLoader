#include "sandloader/live_change_sets.hpp"
#include "sandloader/live_interiors.hpp"
#include "sandloader/loose_dlc.hpp"
#include "sandloader/map_data.hpp"
#include "sandloader/rpf.hpp"
#include "mini_xml.hpp"
#include <algorithm>
#include <format>
#include <map>
#include <set>

namespace sandloader {
std::size_t LiveChangeSetPackage::proxies() const {
    return static_cast<std::size_t>(
        std::count_if(maps.begin(), maps.end(), [](const LiveChangeSetMap& map) { return map.interior; }));
}
}  // namespace sandloader
namespace sandloader::live_change_sets {
namespace {
constexpr std::uintmax_t file_limit = 32 * 1024 * 1024;
using mini_xml::trim;
using mini_xml::truthy;
using mini_xml::Xml;
Bytes read_small(const fs::path& path) {
    std::error_code ec;
    auto size = fs::file_size(path, ec);
    if (ec || size > file_limit) throw std::runtime_error("is unreadable or larger than 32 MiB");
    return read_loose(path);
}
std::string leaf_of(std::string_view path) {
    auto slash = path.find_last_of('/');
    return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}
std::string extension_of(std::string_view leaf) {
    auto dot = leaf.find_last_of('.');
    return dot == std::string_view::npos ? std::string{} : lower_ascii(leaf.substr(dot));
}
std::string stem_of(std::string_view leaf) {
    auto dot = leaf.find_last_of('.');
    return lower_ascii(dot == std::string_view::npos ? leaf : leaf.substr(0, dot));
}
bool streamable(std::string_view extension) {
    return extension == ".ymap" || extension == ".ytyp" || extension == ".ybn" || extension == ".ydr" ||
           extension == ".ydd" || extension == ".ytd" || extension == ".yft";
}
// The unpacked new DLC pack archive a record lives in, or empty.
std::string loose_pack(const Discovery& d, const Override& file) {
    if (file.archive_path.empty() || file.inner_path.empty()) return {};
    auto outer = archive_segments(file.archive_path).front();
    if (!loose_dlc_pack_name(outer)) return {};
    std::error_code ec;
    if (fs::exists(d.game_root / fs::path(outer), ec) || ec) return {};
    return outer;
}
// "dlc_<pack>:/%PLATFORM%/levels/..." on the pack's device -> "x64/levels/..."; empty when on another device.
std::string pack_path(std::string_view filename, std::string_view device) {
    auto separator = filename.find(":/");
    if (separator == std::string_view::npos || device.empty() ||
        !lower_ascii(filename.substr(0, separator)).starts_with(device))
        return {};
    auto path = normalize(filename.substr(separator + 2));
    for (auto platform = path.find("%platform%"); platform != std::string::npos; platform = path.find("%platform%"))
        path.replace(platform, 10, "x64");
    return path;
}
struct Member {
    const Override* file;
    std::string inner, archive, leaf, extension;  // archive: map archive inside the pack, relative to it
};
struct Candidate {
    LiveChangeSetPackage result;
    std::vector<Member> members;
    const Override *content = nullptr, *setup = nullptr;
};
// Change-set fields the switch handles; anything else with content refuses.
bool empty_or(const Xml& field, std::initializer_list<std::string_view> allowed) {
    return field.empty() || std::find(allowed.begin(), allowed.end(), field.name) != allowed.end();
}
// Whether a content.xml defines at least one change set with map data (what makes a pack a change-set map pack).
bool has_map_change_sets(const Xml& content) {
    auto sets = content.child("contentChangeSets");
    if (!sets) return false;
    for (const auto& item : sets->children)
        if (auto data = item.child("mapChangeSetData"); data && !data->children.empty()) return true;
    return false;
}
// The pack's own checks; empty when it may stay mounted while disabled and switch live.
std::string check(const Discovery& d, const ModPackage& mod, Candidate& c, const Xml& content_xml) {
    auto& result = c.result;
    if (!d.loose_dlc_enabled) return "unpacked DLC packs are disabled by [Loader] LooseDlc=0";
    if (!result.archive.ends_with("/dlc.rpf")) return "the pack archive is not a dlc.rpf";
    for (const auto& file : d.candidates)
        if (file.mod_id != mod.id && loose_pack(d, file) == result.archive)
            return std::format("{} also adds {} to the same DLC pack",
                               file.mod_id.empty() ? "loose files" : file.mod_id, file.relative_path);
    std::set<std::string> archives;
    for (auto& m : c.members) {
        if (m.inner.find('/') == std::string::npos) {
            if (m.leaf == "content.xml" || m.leaf == "setup2.xml") continue;
            return m.inner + " at the pack root is not map content";
        }
        auto rpf = m.inner.find(".rpf/");
        if (rpf == std::string::npos) return m.inner + " is not inside a map archive (<name>.rpf folder)";
        m.archive = m.inner.substr(0, rpf + 4);
        if (m.inner.find(".rpf/", rpf + 5) != std::string::npos)
            return m.inner + ": nested archives inside map archives are not supported";
        if (!streamable(m.extension) && m.leaf != "_manifest.ymf")
            return m.inner + " is not map content (only YMAP/YTYP/YBN/YDR/YDD/YTD/YFT and _manifest.ymf)";
        archives.insert(m.archive);
    }
    if (!c.content || !c.setup) return "the pack lacks content.xml or setup2.xml at its root";
    if (archives.empty()) return "the pack has no map archive";
    // setup2.xml: device, content.xml, name, no script, only GROUP_STARTUP (empty sets) and GROUP_MAP_SP.
    std::string device;
    std::vector<std::string> sp_sets, startup_sets;
    try {
        auto xml = mini_xml::parse(read_small(c.setup->disk_path));
        auto name = xml.child("deviceName"), dat = xml.child("datFile"), script = xml.child("startupScript"),
             hash = xml.child("nameHash");
        if (!name || trim(name->text).empty()) return "setup2.xml has no deviceName";
        device = lower_ascii(trim(name->text));
        if (!dat || lower_ascii(trim(dat->text)) != "content.xml") return "setup2.xml does not use content.xml";
        if (script && !trim(script->text).empty()) return "setup2.xml starts a script";
        if (!hash || trim(hash->text).empty()) return "setup2.xml has no nameHash";
        if (truthy(xml.child("isLevelPack"))) return "setup2.xml declares a level pack";
        if (auto sub = xml.child("subPackCount");
            sub && sub->attributes.contains("value") && trim(sub->attributes.at("value")) != "0")
            return "setup2.xml declares sub-packs";
        if (auto own = xml.child("contentChangeSets"); own && !own->empty())
            return "setup2.xml lists change sets outside groups";
        result.name_hash = map_data::name_hash(trim(hash->text));
        if (auto groups = xml.child("contentChangeSetGroups"))
            for (const auto& group : groups->children) {
                auto group_name = group.child("NameHash");
                auto label = group_name ? trim(group_name->text) : std::string{};
                auto group_hash = map_data::name_hash(label);
                std::vector<std::string> names;
                if (auto list = group.child("ContentChangeSets"))
                    for (const auto& item : list->children) names.push_back(trim(item.text));
                if (group_hash == group_map_sp)
                    sp_sets.insert(sp_sets.end(), names.begin(), names.end());
                else if (group_hash == group_startup)
                    startup_sets.insert(startup_sets.end(), names.begin(), names.end());
                else if (group_hash == group_map)
                    return "setup2.xml has GROUP_MAP (multiplayer) change sets";
                else
                    return "setup2.xml has the change-set group " + label + " (only GROUP_MAP_SP switches live)";
            }
        if (sp_sets.empty()) return "setup2.xml has no GROUP_MAP_SP change sets";
    } catch (const std::exception& e) { return std::string("setup2.xml cannot be read: ") + e.what(); }
    // content.xml: disabled RPF_FILE map archives of the pack; change sets that only enable them through map data.
    std::map<std::string, std::string> registered;  // lowercase filename -> archive
    std::set<std::string> overlays;
    struct SetData {
        std::vector<std::string> archives;
        bool map = false, loading = false;
    };
    std::map<std::uint32_t, SetData> defined;
    try {
        // Data files first (change sets name them), then everything else, whatever the section order.
        for (int pass = 0; pass < 2; ++pass)
            for (const auto& section : content_xml.children) {
                if ((section.name == "dataFiles") != (pass == 0)) continue;
                if (section.name == "dataFiles") {
                    for (const auto& item : section.children) {
                        for (const auto& field : item.children)
                            if (!std::set<std::string>{"filename", "fileType", "overlay", "disabled", "persistent",
                                                       "locked", "loadCompletely", "enforceLsnSorting", "contents",
                                                       "installPartition"}
                                     .contains(field.name))
                                return "content.xml data file uses <" + field.name + ">";
                        auto name = item.child("filename"), type = item.child("fileType");
                        auto filename = name ? trim(name->text) : std::string{};
                        if (!type || trim(type->text) != "RPF_FILE")
                            return std::format(
                                "content.xml registers {} as {} (only RPF_FILE map archives switch live)", filename,
                                type ? trim(type->text) : "?");
                        auto path = pack_path(filename, device);
                        if (path.empty()) return "content.xml references " + filename + " outside the pack";
                        if (!archives.contains(path))
                            return "content.xml references " + filename + ", which is not a map archive of the pack";
                        if (!truthy(item.child("disabled")))
                            return "content.xml mounts " + filename + " enabled (outside the change sets)";
                        if (truthy(item.child("overlay"))) overlays.insert(path);
                        registered[lower_ascii(filename)] = path;
                    }
                } else if (section.name == "contentChangeSets") {
                    for (const auto& item : section.children) {
                        auto name = item.child("changeSetName");
                        auto label = name ? trim(name->text) : std::string{};
                        if (label.empty()) return "content.xml has a change set without changeSetName";
                        SetData data;
                        for (const auto& field : item.children) {
                            if (field.name == "mapChangeSetData") {
                                for (const auto& map : field.children)
                                    for (const auto& part : map.children) {
                                        if (part.name == "associatedMap") continue;
                                        if (part.name == "filesToEnable") {
                                            for (const auto& entry : part.children) {
                                                auto target = registered.find(lower_ascii(trim(entry.text)));
                                                if (target == registered.end())
                                                    return "content.xml change set " + label + " enables " +
                                                           trim(entry.text) + ", which the pack does not register";
                                                data.archives.push_back(target->second);
                                            }
                                            continue;
                                        }
                                        if (!part.empty())
                                            return "content.xml change set " + label + " uses <" + part.name +
                                                   "> in its map data";
                                    }
                                data.map = data.map || !field.children.empty();
                                continue;
                            }
                            if (field.name == "requiresLoadingScreen") {
                                data.loading = truthy(&field);
                                continue;
                            }
                            if (!empty_or(field, {"changeSetName", "loadingScreenContext", "useCacheLoader"}))
                                return "content.xml change set " + label + " uses <" + field.name + ">";
                        }
                        defined[map_data::name_hash(label)] = std::move(data);
                    }
                } else if (!section.empty())
                    return "content.xml uses <" + section.name + ">";
            }
    } catch (const std::exception& e) { return std::string("content.xml cannot be read: ") + e.what(); }
    for (const auto& archive : archives)
        if (!std::any_of(registered.begin(), registered.end(), [&](const auto& r) { return r.second == archive; }))
            return archive + " is not registered by content.xml";
    for (const auto& name : startup_sets) {
        auto found = defined.find(map_data::name_hash(name));
        if (found != defined.end() && (found->second.map || !found->second.archives.empty()))
            return "GROUP_STARTUP change set " + name + " changes files (it would apply while the mod is off)";
    }
    std::set<std::string> enabled;
    for (const auto& name : sp_sets) {
        auto hash = map_data::name_hash(name);
        auto found = defined.find(hash);
        if (found == defined.end()) return "GROUP_MAP_SP change set " + name + " is not defined in content.xml";
        if (found->second.archives.empty()) return "GROUP_MAP_SP change set " + name + " enables no map archive";
        if (std::any_of(result.sets.begin(), result.sets.end(), [&](const LiveChangeSet& s) { return s.hash == hash; }))
            return "GROUP_MAP_SP lists " + name + " twice";
        result.sets.push_back({name, hash, found->second.archives, found->second.loading});
        enabled.insert(found->second.archives.begin(), found->second.archives.end());
    }
    for (const auto& [hash, data] : defined)
        if ((data.map || !data.archives.empty()) &&
            std::none_of(result.sets.begin(), result.sets.end(),
                         [&](const LiveChangeSet& s) { return s.hash == hash; }))
            return std::format("content.xml change set {:#010x} with map data is in no GROUP_MAP_SP group", hash);
    for (const auto& archive : archives)
        if (!enabled.contains(archive)) return archive + " is never enabled by a GROUP_MAP_SP change set";
    result.overlay_archives.assign(overlays.begin(), overlays.end());
    // Names: maps of non-overlay archives are the pack's own; overlay members replace stock files of the same name.
    std::map<std::uint32_t, std::string> maps, types, bounds;
    for (const auto& m : c.members) {
        if (m.archive.empty()) continue;
        auto stem = stem_of(m.leaf);
        bool overlay = overlays.contains(m.archive);
        if (!overlay) {
            if (m.extension == ".ymap")
                maps[map_data::name_hash(stem)] = stem;
            else if (m.extension == ".ytyp")
                types[map_data::name_hash(stem)] = stem;
            else if (m.extension == ".ybn")
                bounds[map_data::name_hash(stem)] = stem;
        } else if (m.leaf == "_manifest.ymf")
            return m.inner + ": a manifest in an overlay archive would change stock maps";
        if (streamable(m.extension)) {
            result.files.push_back(lower_ascii(m.leaf));
            result.file_archives.push_back(m.archive);
        }
    }
    std::set<std::uint32_t> mlo_archetypes;
    for (const auto& m : c.members)
        if (m.extension == ".ytyp") try {
                for (const auto& a : map_data::read_types(read_small(m.file->disk_path)).archetypes)
                    if (a.mlo) mlo_archetypes.insert(a.name);
            } catch (const std::exception& e) { return m.inner + " cannot be read: " + e.what(); }
    // _manifest.ymf: the game appends its dependencies at mount and never removes them (revert keeps defs), so the
    // maps, YTYPs, groups and interiors that RECEIVE dependencies must be the pack's own (non-overlay) ones; what they
    // depend on may be stock (an own map needing a stock YTYP is inert while the pack is off). Grouped collisions
    // must be own as well (a stock one would follow the pack's map group).
    auto foreign = [](std::uint32_t hash) { return std::format("{:#010x}", hash); };
    for (const auto& m : c.members)
        if (m.leaf == "_manifest.ymf") {
            map_data::Manifest manifest;
            try {
                manifest = map_data::read_manifest(read_small(m.file->disk_path));
            } catch (const std::exception& e) { return m.inner + " cannot be read: " + e.what(); }
            if (manifest.hd_bindings) return "_manifest.ymf binds HD textures";
            for (const auto& [map, deps] : manifest.map_types)
                if (!maps.contains(map))
                    return "_manifest.ymf gives dependencies to map " + foreign(map) +
                           ", which the package does not own";
            for (const auto& [type, deps] : manifest.type_parents)
                if (!types.contains(type))
                    return "_manifest.ymf gives dependencies to type file " + foreign(type) +
                           ", which the package does not own";
            for (const auto& group : manifest.map_groups) {
                if (!maps.contains(group.name))
                    return "_manifest.ymf defines map group " + foreign(group.name) +
                           ", which is not a map of the package";
                for (auto b : group.bounds)
                    if (!bounds.contains(b))
                        return "_manifest.ymf groups collision " + foreign(b) + ", which the package does not own";
            }
            for (const auto& interior : manifest.interiors) {
                if (!mlo_archetypes.contains(interior.name))
                    return "_manifest.ymf lists interior " + foreign(interior.name) +
                           ", which the package does not define";
                for (auto b : interior.bounds)
                    if (!bounds.contains(b))
                        return "_manifest.ymf lists collision " + foreign(b) + ", which the package does not own";
            }
        }
    // Every YMAP: where it is (the player must stay away from that area while the pack switches), and its interior.
    for (const auto& m : c.members)
        if (m.extension == ".ymap") {
            map_data::Header header;
            try {
                header = map_data::read(read_small(m.file->disk_path));
            } catch (const std::exception& e) { return m.inner + " cannot be read: " + e.what(); }
            if (header.mlo_instances > 1)
                return std::format("{} places {} interiors; only one MLO instance per YMAP is supported", m.inner,
                                   header.mlo_instances);
            LiveChangeSetMap map;
            map.name = stem_of(m.leaf);
            map.hash = map_data::name_hash(map.name);
            map.overlay = overlays.contains(m.archive);
            bool any = false;
            for (const auto* box : {&header.streaming, &header.entities}) {
                if (box->min == box->max) continue;
                for (int i = 0; i < 3; ++i) {
                    map.area[i] = any ? std::min(map.area[i], box->min[i]) : box->min[i];
                    map.area[3 + i] = any ? std::max(map.area[3 + i], box->max[i]) : box->max[i];
                }
                any = true;
            }
            if (!any) return m.inner + " has no extents (the switch could not keep the player away from it)";
            if (header.mlo_instances) {
                map.interior = true;
                map.archetype = header.mlos.front().archetype;
            }
            result.maps.push_back(std::move(map));
        }
    if (result.maps.empty()) return "the pack has no YMAP";
    return {};
}
}  // namespace
std::vector<LiveChangeSetPackage> classify(const Discovery& d) {
    std::vector<LiveChangeSetPackage> output;
    if (d.game_root.empty()) return output;
    std::vector<Candidate> candidates;
    for (const auto& mod : d.packages) {
        if (!mod.valid || !mod.scan_complete) continue;
        if (auto interior = live_interiors::find(d, mod.id); interior && interior->refusal.empty()) continue;
        Candidate c;
        c.result.mod_id = mod.id;
        bool any = false, elsewhere = false;
        for (const auto& file : d.candidates)
            if (file.mod_id == mod.id) {
                any = true;
                auto pack = loose_pack(d, file);
                if (pack.empty()) {
                    elsewhere = true;
                    continue;
                }
                if (c.result.archive.empty())
                    c.result.archive = pack;
                else if (c.result.archive != pack) {
                    elsewhere = true;
                    continue;
                }
                Member m{&file,
                         file.relative_path.substr(pack.size() + 1),
                         {},
                         lower_ascii(leaf_of(file.relative_path)),
                         {}};
                m.extension = extension_of(m.leaf);
                if (m.inner == "content.xml")
                    c.content = &file;
                else if (m.inner == "setup2.xml")
                    c.setup = &file;
                c.members.push_back(std::move(m));
            }
        if (!any || !c.content) continue;
        // Only packs whose content.xml has map change sets are change-set map packs; unreadable XML keeps the old rules.
        Xml content;
        try {
            content = mini_xml::parse(read_small(c.content->disk_path));
            if (!has_map_change_sets(content)) continue;
        } catch (const std::exception&) { continue; }
        c.result.pack = *loose_dlc_pack_name(c.result.archive);
        if (elsewhere)
            c.result.refusal = "the package has files outside its one unpacked DLC pack";
        else
            c.result.refusal = check(d, mod, c, content);
        candidates.push_back(std::move(c));
    }
    // A name shared with any other mod (any state) or loose file: either another pack overlays the same stock file
    // (the game's override map keeps one previous owner, so reverting out of order restores a closed archive) or a
    // file of the same name would change with this pack.
    for (auto& c : candidates) {
        if (!c.result.refusal.empty()) continue;
        std::set<std::string> own(c.result.files.begin(), c.result.files.end());
        for (const auto& file : d.candidates) {
            if (file.mod_id == c.result.mod_id) continue;
            auto leaf = lower_ascii(leaf_of(file.relative_path));
            if (!own.contains(leaf)) continue;
            auto index = std::find(c.result.files.begin(), c.result.files.end(), leaf) - c.result.files.begin();
            bool overlay = std::find(c.result.overlay_archives.begin(), c.result.overlay_archives.end(),
                                     c.result.file_archives[index]) != c.result.overlay_archives.end();
            c.result.refusal = std::format("{} has the same name as a file of {}{}", leaf,
                                           file.mod_id.empty() ? "the loose files" : file.mod_id,
                                           overlay ? " (both would overlay the same stock file)" : "");
            break;
        }
        if (!c.result.refusal.empty()) continue;
        for (const auto& other : candidates) {
            if (&other == &c || other.result.name_hash != c.result.name_hash || !c.result.name_hash) continue;
            c.result.refusal = "setup2.xml nameHash is also used by " + other.result.mod_id;
            break;
        }
    }
    for (auto& c : candidates) output.push_back(std::move(c.result));
    return output;
}
void apply(Discovery& d) {
    d.live_change_sets = classify(d);
    for (auto& mod : d.packages)
        if (auto found = find(d, mod.id)) mod.live_change_set = found->refusal.empty();
}
const LiveChangeSetPackage* find(const Discovery& d, std::string_view id) {
    for (const auto& p : d.live_change_sets)
        if (p.mod_id == id) return &p;
    return nullptr;
}
std::size_t reserved_proxies(const Discovery& d) {
    std::size_t count = 0;
    for (const auto& p : d.live_change_sets)
        if (p.refusal.empty()) count += p.proxies();
    return count;
}
}  // namespace sandloader::live_change_sets
