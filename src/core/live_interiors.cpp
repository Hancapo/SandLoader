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
std::size_t LiveInteriorPackage::proxies() const {
    return static_cast<std::size_t>(
        std::count_if(maps.begin(), maps.end(), [](const LiveInteriorMap& map) { return map.interior; }));
}
}  // namespace sandloader
namespace sandloader::live_interiors {
namespace {
constexpr std::uintmax_t file_limit = 32 * 1024 * 1024;
using mini_xml::trim;
using mini_xml::truthy;
using mini_xml::Xml;
using mini_xml::XmlReader;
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
    if (outer == file.archive_path && file.inner_path.empty()) return {};
    if (!loose_dlc_pack_name(outer)) return {};
    std::error_code ec;
    if (fs::exists(d.game_root / fs::path(outer), ec) || ec) return {};
    return outer;
}
struct Member {
    const Override* file;
    std::string inner, archive, leaf, extension;  // archive: map archive inside the pack, relative to it
};
struct Candidate {
    LiveInteriorPackage result;
    std::vector<Member> members;
    std::map<std::string, const Override*> ymaps;  // stem -> file
};
// The pack's own checks; empty when it may be mounted while disabled and switched live.
std::string check(const Discovery& d, const ModPackage& mod, Candidate& c, bool gameconfig_replaced) {
    auto& result = c.result;
    if (!d.loose_dlc_enabled) return "unpacked DLC packs are disabled by [Loader] LooseDlc=0";
    if (gameconfig_replaced) return "a mod replaces gameconfig.xml, so SandLoader cannot reserve interior proxy slots";
    if (!result.archive.ends_with("/dlc.rpf")) return "the pack archive is not a dlc.rpf";
    // Only this package may contribute to the pack (no merged files of other mods or loose files).
    for (const auto& file : d.candidates)
        if (file.mod_id != mod.id && loose_pack(d, file) == result.archive)
            return std::format("{} also adds {} to the same DLC pack",
                               file.mod_id.empty() ? "loose files" : file.mod_id, file.relative_path);
    const Override *content = nullptr, *setup = nullptr;
    std::set<std::string> archives;
    for (auto& m : c.members) {
        auto slash = m.inner.find('/');
        if (slash == std::string::npos) {
            if (m.leaf == "content.xml") {
                content = m.file;
                continue;
            }
            if (m.leaf == "setup2.xml") {
                setup = m.file;
                continue;
            }
            return m.inner + " at the pack root is not interior map content";
        }
        auto rpf = m.inner.find(".rpf/");
        if (rpf == std::string::npos) return m.inner + " is not inside a map archive (<name>.rpf folder)";
        m.archive = m.inner.substr(0, rpf + 4);
        if (m.inner.find(".rpf/", rpf + 5) != std::string::npos)
            return m.inner + ": nested archives inside map archives are not supported";
        if (!streamable(m.extension) && m.leaf != "_manifest.ymf")
            return m.inner + " is not interior map content (only YMAP/YTYP/YBN/YDR/YDD/YTD/YFT and _manifest.ymf)";
        archives.insert(m.archive);
    }
    if (!content || !setup) return "the pack lacks content.xml or setup2.xml at its root";
    if (archives.empty()) return "the pack has no map archive";
    // setup2.xml: the pack's device, its content.xml and no startup script.
    std::string device;
    try {
        auto bytes = read_small(setup->disk_path);
        auto xml = XmlReader(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())).document();
        auto name = xml.child("deviceName"), dat = xml.child("datFile"), script = xml.child("startupScript");
        if (!name || trim(name->text).empty()) return "setup2.xml has no deviceName";
        device = lower_ascii(trim(name->text));
        if (!dat || lower_ascii(trim(dat->text)) != "content.xml") return "setup2.xml does not use content.xml";
        if (script && !trim(script->text).empty()) return "setup2.xml starts a script";
    } catch (const std::exception& e) { return std::string("setup2.xml cannot be read: ") + e.what(); }
    // content.xml: only RPF_FILE entries for the pack's own map archives, change sets that only enable them.
    try {
        auto bytes = read_small(content->disk_path);
        auto xml = XmlReader(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())).document();
        std::set<std::string> listed, files;
        for (const auto& section : xml.children) {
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
                        return std::format("content.xml registers {} as {} (only RPF_FILE map archives switch live)",
                                           filename, type ? trim(type->text) : "?");
                    if (truthy(item.child("overlay"))) return "content.xml overlays " + filename;
                    auto separator = filename.find(":/");
                    if (separator == std::string::npos ||
                        !lower_ascii(filename.substr(0, separator)).starts_with(device))
                        return "content.xml references " + filename + " outside the pack";
                    auto path = normalize(filename.substr(separator + 2));
                    for (auto platform = path.find("%platform%"); platform != std::string::npos;
                         platform = path.find("%platform%"))
                        path.replace(platform, 10, "x64");
                    if (!archives.contains(path))
                        return "content.xml references " + filename + ", which is not a map archive of the pack";
                    listed.insert(path);
                    files.insert(lower_ascii(filename));
                }
            } else if (section.name == "contentChangeSets") {
                for (const auto& item : section.children)
                    for (const auto& field : item.children) {
                        if (field.name == "changeSetName" || field.name == "useCacheLoader") continue;
                        if (field.name == "filesToEnable") {
                            for (const auto& entry : field.children)
                                if (!files.contains(lower_ascii(trim(entry.text))))
                                    return "content.xml change set enables " + trim(entry.text) +
                                           ", which the pack does not register";
                            continue;
                        }
                        if (!field.empty()) return "content.xml change set uses <" + field.name + ">";
                    }
            } else if (!section.empty() && section.name != "dataFiles")
                return "content.xml uses <" + section.name + ">";
        }
        for (const auto& archive : archives)
            if (!listed.contains(archive)) return archive + " is not registered by content.xml";
    } catch (const std::exception& e) { return std::string("content.xml cannot be read: ") + e.what(); }
    // Names the package owns.
    std::map<std::uint32_t, std::string> maps, types, bounds;
    for (const auto& m : c.members) {
        auto stem = stem_of(m.leaf);
        if (m.extension == ".ymap")
            maps[map_data::name_hash(stem)] = stem;
        else if (m.extension == ".ytyp")
            types[map_data::name_hash(stem)] = stem;
        else if (m.extension == ".ybn")
            bounds[map_data::name_hash(stem)] = stem;
        if (streamable(m.extension)) {
            result.files.push_back(lower_ascii(m.leaf));
            result.file_archives.push_back(m.archive);
        }
    }
    if (types.empty()) return "the pack has no YTYP";
    std::set<std::uint32_t> mlo_archetypes;
    for (const auto& m : c.members)
        if (m.extension == ".ytyp") try {
                for (const auto& a : map_data::read_types(read_small(m.file->disk_path)).archetypes) {
                    result.archetypes.push_back(a.name);
                    if (a.mlo) mlo_archetypes.insert(a.name);
                }
            } catch (const std::exception& e) { return m.inner + " cannot be read: " + e.what(); }
    // _manifest.ymf: every reference must name the package's own files.
    map_data::Manifest manifest;
    for (const auto& m : c.members)
        if (m.leaf == "_manifest.ymf") try {
                auto part = map_data::read_manifest(read_small(m.file->disk_path));
                for (auto& g : part.map_groups) manifest.map_groups.push_back(std::move(g));
                for (auto& g : part.interiors) manifest.interiors.push_back(std::move(g));
                for (auto& t : part.map_types) manifest.map_types.push_back(std::move(t));
                for (auto& t : part.type_parents) manifest.type_parents.push_back(std::move(t));
                manifest.hd_bindings += part.hd_bindings;
            } catch (const std::exception& e) { return m.inner + " cannot be read: " + e.what(); }
    if (manifest.hd_bindings) return "_manifest.ymf binds HD textures";
    auto foreign = [](std::uint32_t hash) { return std::format("{:#010x}", hash); };
    std::set<std::uint32_t> typed_maps;
    for (const auto& [map, deps] : manifest.map_types) {
        if (!maps.contains(map))
            return "_manifest.ymf gives dependencies to map " + foreign(map) + ", which the package does not own";
        for (auto type : deps)
            if (!types.contains(type))
                return "_manifest.ymf makes " + maps[map] + " depend on " + foreign(type) +
                       ", which the package does not own";
        if (!deps.empty()) typed_maps.insert(map);
    }
    for (const auto& [type, deps] : manifest.type_parents) {
        if (!types.contains(type))
            return "_manifest.ymf gives dependencies to type file " + foreign(type) +
                   ", which the package does not own";
        for (auto parent : deps)
            if (!types.contains(parent))
                return "_manifest.ymf makes " + types[type] + " depend on " + foreign(parent) +
                       ", which the package does not own";
    }
    std::set<std::uint32_t> grouped;
    for (const auto& group : manifest.map_groups) {
        if (!maps.contains(group.name))
            return "_manifest.ymf defines map group " + foreign(group.name) + ", which is not a map of the package";
        for (auto b : group.bounds) {
            if (!bounds.contains(b))
                return "_manifest.ymf groups collision " + foreign(b) + ", which the package does not own";
            grouped.insert(b);
        }
    }
    for (const auto& interior : manifest.interiors) {
        if (!mlo_archetypes.contains(interior.name))
            return "_manifest.ymf lists interior " + foreign(interior.name) + ", which the package does not define";
        for (auto b : interior.bounds) {
            if (!bounds.contains(b))
                return "_manifest.ymf lists collision " + foreign(b) + ", which the package does not own";
            grouped.insert(b);
        }
    }
    // Collision outside the maps' groups would stay solid while the interior is hidden.
    for (const auto& [hash, name] : bounds)
        if (!grouped.contains(hash) && !mlo_archetypes.contains(hash))
            return name +
                   ".ybn is not grouped with its map (not an interior collision and not in a _manifest.ymf map group)";
    // The maps themselves.
    for (const auto& [stem, file] : c.ymaps) {
        map_data::Header header;
        try {
            header = map_data::read(read_small(file->disk_path));
        } catch (const std::exception& e) { return stem + ".ymap cannot be read: " + e.what(); }
        if (header.flags & 1) return stem + ".ymap is already script-managed (IPL); a script decides when it appears";
        if (header.flags & ~1u) return std::format("{}.ymap has map flags {:#x}", stem, header.flags);
        if (header.content_flags & 0x180) return stem + ".ymap carries LOD or distant lights";
        if (header.content_flags & ~(map_data::live_content_flags | 0x8u))
            return std::format("{}.ymap has content flags {:#x} (occluders or instances)", stem, header.content_flags);
        if (!header.unsupported.empty())
            return std::format("{}.ymap contains {} ({})", stem, header.unsupported.front().first,
                               header.unsupported.front().second);
        if (header.mlo_instances > 1)
            return std::format("{}.ymap places {} interiors; only one MLO instance per YMAP is supported", stem,
                               header.mlo_instances);
        LiveInteriorMap map;
        map.name = stem;
        map.hash = map_data::name_hash(stem);
        map.parent = header.parent;
        for (int i = 0; i < 3; ++i) {
            map.entities[i] = header.entities.min[i];
            map.entities[3 + i] = header.entities.max[i];
        }
        if (header.parent && !maps.contains(header.parent))
            return std::format("{}.ymap has the parent map {} outside the package", stem, foreign(header.parent));
        if (header.mlo_instances) {
            map.interior = true;
            map.archetype = header.mlos.front().archetype;
            if (!mlo_archetypes.contains(map.archetype))
                return std::format("{}.ymap places interior {}, which the package's YTYPs do not define", stem,
                                   foreign(map.archetype));
            // Without a manifest type dependency the game creates no proxy and crashes when the interior streams in.
            if (!typed_maps.contains(map.hash))
                return stem + ".ymap has no _manifest.ymf type dependency (the game would create no interior proxy)";
        }
        result.maps.push_back(std::move(map));
    }
    // Parents first (depth within the package; cycles refused).
    for (auto& map : result.maps) {
        auto parent = map.parent;
        while (parent) {
            if (++map.depth > 3) return map.name + ".ymap has a parent chain deeper than the game supports";
            auto found = std::find_if(result.maps.begin(), result.maps.end(),
                                      [&](const LiveInteriorMap& m) { return m.hash == parent; });
            parent = found == result.maps.end() ? 0 : found->parent;
        }
    }
    std::stable_sort(result.maps.begin(), result.maps.end(),
                     [](const LiveInteriorMap& a, const LiveInteriorMap& b) { return a.depth < b.depth; });
    return {};
}
}  // namespace
std::vector<LiveInteriorPackage> classify(const Discovery& d) {
    std::vector<LiveInteriorPackage> output;
    if (d.game_root.empty()) return output;
    // A gameconfig.xml replacement from an active source stops SandLoader's InteriorProxy reservation.
    bool gameconfig_replaced = std::any_of(d.candidates.begin(), d.candidates.end(), [&](const Override& file) {
        if (file.relative_path != "update/update.rpf/common/data/gameconfig.xml") return false;
        if (file.mod_id.empty()) return true;
        auto owner = std::find_if(d.packages.begin(), d.packages.end(),
                                  [&](const ModPackage& p) { return p.id == file.mod_id; });
        return owner != d.packages.end() && owner->valid && owner->enabled;
    });
    std::vector<Candidate> candidates;
    for (const auto& mod : d.packages) {
        if (!mod.valid || !mod.scan_complete) continue;
        Candidate c;
        c.result.mod_id = mod.id;
        bool any = false, mlo = false, elsewhere = false;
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
                else if (c.result.archive != pack)
                    elsewhere = true;
                if (pack != c.result.archive) continue;
                Member m{&file,
                         file.relative_path.substr(pack.size() + 1),
                         {},
                         lower_ascii(leaf_of(file.relative_path)),
                         {}};
                m.extension = extension_of(m.leaf);
                if (m.extension == ".ymap") {
                    c.ymaps[stem_of(m.leaf)] = &file;
                    // A package is an interior package once one of its YMAPs places an MLO instance.
                    try {
                        mlo = mlo || map_data::read(read_small(file.disk_path)).mlo_instances;
                    } catch (const std::exception&) {}
                }
                c.members.push_back(std::move(m));
            }
        if (!any || !mlo) continue;
        c.result.pack = *loose_dlc_pack_name(c.result.archive);
        if (elsewhere)
            c.result.refusal = "the package has files outside its one unpacked DLC pack";
        else
            c.result.refusal = check(d, mod, c, gameconfig_replaced);
        candidates.push_back(std::move(c));
    }
    // Names shared with any other mod (any state) or loose file would change the other one while hidden.
    for (auto& c : candidates) {
        if (!c.result.refusal.empty()) continue;
        std::set<std::string> own(c.result.files.begin(), c.result.files.end());
        for (const auto& file : d.candidates) {
            if (file.mod_id == c.result.mod_id) continue;
            auto leaf = lower_ascii(leaf_of(file.relative_path));
            if (own.contains(leaf)) {
                c.result.refusal = std::format("{} has the same name as a file of {}", leaf,
                                               file.mod_id.empty() ? "the loose files" : file.mod_id);
                break;
            }
        }
        if (!c.result.refusal.empty()) continue;
        for (const auto& other : candidates) {
            if (&other == &c) continue;
            for (auto a : c.result.archetypes)
                if (std::find(other.result.archetypes.begin(), other.result.archetypes.end(), a) !=
                    other.result.archetypes.end()) {
                    c.result.refusal = std::format("archetype {:#010x} is also defined by {}", a, other.result.mod_id);
                    break;
                }
            if (!c.result.refusal.empty()) break;
        }
    }
    for (auto& c : candidates) output.push_back(std::move(c.result));
    return output;
}
void apply(Discovery& d) {
    d.live_interiors = classify(d);
    for (auto& mod : d.packages)
        if (auto found = find(d, mod.id)) mod.live_interior = found->refusal.empty();
}
const LiveInteriorPackage* find(const Discovery& d, std::string_view id) {
    for (const auto& p : d.live_interiors)
        if (p.mod_id == id) return &p;
    return nullptr;
}
std::size_t reserved_proxies(const Discovery& d) {
    std::size_t count = 0;
    for (const auto& p : d.live_interiors)
        if (p.refusal.empty()) count += p.proxies();
    return count;
}
}  // namespace sandloader::live_interiors
