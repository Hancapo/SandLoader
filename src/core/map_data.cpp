#include "sandloader/map_data.hpp"
#include <zlib.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>

namespace sandloader::map_data {
namespace {
constexpr std::uint32_t rsc7 = 0x37435352;
// META entry data types (CodeWalker MetaStructureEntryDataType numbering).
constexpr std::uint8_t structure_type = 0x05, pointer_type = 0x07, hash_type = 0x4a, vector_type = 0x33,
                       vector4_type = 0x34, array_type = 0x52;
template <class T>
T at(std::span<const std::uint8_t> bytes, std::size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < sizeof(T))
        throw std::runtime_error("map resource field is out of range");
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}
// RSC7 page flags: base page 0x200<<(flags&15) times the page-count fields.
std::size_t pages(std::uint32_t flags) {
    std::size_t count = ((flags >> 27) & 1) + (((flags >> 26) & 1) << 1) + (((flags >> 25) & 1) << 2) +
                        (((flags >> 24) & 1) << 3) + (((flags >> 17) & 0x7f) << 4) + (((flags >> 11) & 0x3f) << 5) +
                        (((flags >> 7) & 0xf) << 6) + (((flags >> 5) & 3) << 7) + (((flags >> 4) & 1) << 8);
    return (std::size_t(0x200) << (flags & 0xf)) * count;
}
Bytes inflate(std::span<const std::uint8_t> input, std::size_t limit) {
    if (input.size() > UINT_MAX || limit >= UINT_MAX) throw std::runtime_error("map resource is too large");
    z_stream stream{};
    if (inflateInit2(&stream, -15) != Z_OK) throw std::runtime_error("inflate initialization failed");
    struct End {
        z_stream* s;
        ~End() { inflateEnd(s); }
    } end{&stream};
    Bytes output(limit + 1);
    stream.next_in = const_cast<Bytef*>(input.data());
    stream.avail_in = static_cast<uInt>(input.size());
    stream.next_out = output.data();
    stream.avail_out = static_cast<uInt>(output.size());
    if (inflate(&stream, Z_FINISH) != Z_STREAM_END || stream.total_out > limit)
        throw std::runtime_error("map resource payload does not inflate");
    output.resize(stream.total_out);
    return output;
}
Bytes deflate(std::span<const std::uint8_t> input) {
    if (input.size() > UINT_MAX / 2) throw std::runtime_error("map resource is too large");
    z_stream stream{};
    if (deflateInit2(&stream, 9, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        throw std::runtime_error("deflate initialization failed");
    struct End {
        z_stream* s;
        ~End() { deflateEnd(s); }
    } end{&stream};
    Bytes output(deflateBound(&stream, static_cast<uLong>(input.size())));
    stream.next_in = const_cast<Bytef*>(input.data());
    stream.avail_in = static_cast<uInt>(input.size());
    stream.next_out = output.data();
    stream.avail_out = static_cast<uInt>(output.size());
    if (::deflate(&stream, Z_FINISH) != Z_STREAM_END) throw std::runtime_error("map resource does not deflate");
    output.resize(stream.total_out);
    return output;
}
// element: for arrays, the type and reference of the element info entry (name 0x100).
struct Member {
    std::uint32_t offset;
    std::uint8_t type;
    std::uint32_t reference;
    std::uint8_t element = 0;
    std::uint32_t element_reference = 0;
};
struct Structure {
    std::uint32_t size;
    std::map<std::uint32_t, Member> members;
};
// A META resource opened in memory: system/graphics sections, blocks and structure infos.
class Meta {
    Bytes data_;
    std::span<const std::uint8_t> system_, graphics_;
    std::vector<std::pair<std::uint32_t, std::span<const std::uint8_t>>> blocks_;
    std::map<std::uint32_t, Structure> structures_;
    std::size_t root_ = 0;
    // Resource pointers address the system (0x5xxxxxxx) or graphics (0x6xxxxxxx) section linearly.
    std::span<const std::uint8_t> range(std::uint64_t pointer, std::size_t length) const {
        if ((pointer >> 32) || ((pointer >> 28) != 5 && (pointer >> 28) != 6))
            throw std::runtime_error("map resource pointer is not a resource pointer");
        auto section = (pointer >> 28) == 5 ? system_ : graphics_;
        auto offset = static_cast<std::size_t>(pointer & 0x0fffffff);
        if (offset > section.size() || section.size() - offset < length)
            throw std::runtime_error("map resource pointer is out of range");
        return section.subspan(offset, length);
    }

public:
    explicit Meta(std::span<const std::uint8_t> resource) {
        if (resource.size() < 16 || at<std::uint32_t>(resource, 0) != rsc7)
            throw std::runtime_error("map is not an RSC7 resource");
        if (at<std::uint32_t>(resource, 4) != 2) throw std::runtime_error("map resource is not version 2 META");
        auto system = pages(at<std::uint32_t>(resource, 8)), graphics = pages(at<std::uint32_t>(resource, 12));
        if (!system || system > 64 * 1024 * 1024 || graphics > 64 * 1024 * 1024)
            throw std::runtime_error("map resource page sizes are invalid");
        data_ = inflate(resource.subspan(16), system + graphics);
        if (data_.size() < system) throw std::runtime_error("map resource system pages are truncated");
        std::span<const std::uint8_t> sections(data_);
        system_ = sections.first(system);
        graphics_ = sections.subspan(system);
        auto infos = at<std::uint64_t>(system_, 0x20), blocks = at<std::uint64_t>(system_, 0x30);
        auto info_count = at<std::uint16_t>(system_, 0x48), block_count = at<std::uint16_t>(system_, 0x4c);
        auto root = at<std::int32_t>(system_, 0x1c);
        if (!info_count || !block_count || root < 1 || root > block_count)
            throw std::runtime_error("map resource has no META directory");
        root_ = static_cast<std::size_t>(root - 1);
        auto table = range(infos, std::size_t(info_count) * 32);
        for (std::size_t i = 0; i < info_count; ++i) {
            auto info = table.subspan(i * 32, 32);
            Structure structure{at<std::uint32_t>(info, 0x18), {}};
            auto count = at<std::uint16_t>(info, 0x1e);
            auto entries = range(at<std::uint64_t>(info, 0x10), std::size_t(count) * 16);
            for (std::size_t e = 0; e < count; ++e) {
                auto entry = entries.subspan(e * 16, 16);
                auto name = at<std::uint32_t>(entry, 0);
                // 0x100 entries describe the element type of an array: referenced by index, else the preceding one.
                if (name == 0x100) continue;
                Member member{at<std::uint32_t>(entry, 4), entry[8], at<std::uint32_t>(entry, 12)};
                if (member.type == array_type) {
                    auto element = member.reference < count &&
                                           at<std::uint32_t>(entries.subspan(member.reference * 16, 16), 0) == 0x100
                                       ? member.reference
                                   : e && at<std::uint32_t>(entries.subspan((e - 1) * 16, 16), 0) == 0x100 ? e - 1
                                                                                                           : count;
                    if (element < count) {
                        auto info_entry = entries.subspan(element * 16, 16);
                        member.element = info_entry[8];
                        member.element_reference = at<std::uint32_t>(info_entry, 12);
                    }
                }
                structure.members[name] = member;
            }
            structures_[at<std::uint32_t>(info, 0)] = std::move(structure);
        }
        auto list = range(blocks, std::size_t(block_count) * 16);
        for (std::size_t i = 0; i < block_count; ++i) {
            auto block = list.subspan(i * 16, 16);
            auto length = at<std::int32_t>(block, 4);
            if (length < 0) throw std::runtime_error("map resource block length is negative");
            blocks_.emplace_back(at<std::uint32_t>(block, 0),
                                 range(at<std::uint64_t>(block, 8), static_cast<std::size_t>(length)));
        }
    }
    const std::pair<std::uint32_t, std::span<const std::uint8_t>>& root() const { return blocks_.at(root_); }
    const Structure& structure(std::uint32_t name) const {
        auto found = structures_.find(name);
        if (found == structures_.end())
            throw std::runtime_error(std::format("map resource lacks structure info {:#010x}", name));
        return found->second;
    }
    const Structure* find_structure(std::uint32_t name) const {
        auto found = structures_.find(name);
        return found == structures_.end() ? nullptr : &found->second;
    }
    // META block pointer: block index+1 in the low 12 bits, byte offset above.
    std::pair<std::uint32_t, std::span<const std::uint8_t>> resolve(std::uint32_t pointer) const {
        auto index = pointer & 0xfff;
        if (!index || index > blocks_.size()) throw std::runtime_error("map resource block pointer is invalid");
        const auto& [name, data] = blocks_[index - 1];
        auto offset = static_cast<std::size_t>(pointer >> 12);
        if (offset > data.size()) throw std::runtime_error("map resource block offset is out of range");
        return {name, data.subspan(offset)};
    }
    std::size_t offset_of(std::span<const std::uint8_t> inside) const {
        return static_cast<std::size_t>(inside.data() - data_.data());
    }
    const Bytes& data() const { return data_; }
};
const Member* member(const Structure& structure, std::string_view name, std::uint8_t type = 0) {
    auto found = structure.members.find(joaat(name));
    if (found == structure.members.end()) return nullptr;
    if (type && found->second.type != type)
        throw std::runtime_error(std::format("map member {} has unsupported type {:#04x}", name, found->second.type));
    return &found->second;
}
std::uint16_t array_count(std::span<const std::uint8_t> data, const Member& field) {
    return at<std::uint16_t>(data, field.offset + 8);
}
std::array<float, 3> vector(std::span<const std::uint8_t> data, const Structure& structure, std::string_view name) {
    auto field = member(structure, name, vector_type);
    if (!field) throw std::runtime_error(std::format("map resource lacks {}", name));
    std::array<float, 3> value{at<float>(data, field->offset), at<float>(data, field->offset + 4),
                               at<float>(data, field->offset + 8)};
    for (auto v : value)
        if (!std::isfinite(v)) throw std::runtime_error(std::format("map {} is not finite", name));
    return value;
}
std::uint32_t scalar(std::span<const std::uint8_t> data, const Structure& structure, std::string_view name,
                     bool required = true) {
    auto field = member(structure, name);
    if (!field) {
        if (required) throw std::runtime_error(std::format("map resource lacks {}", name));
        return 0;
    }
    return at<std::uint32_t>(data, field->offset);
}
// An array member of a structure instance; empty when the member is absent or has no elements.
struct Elements {
    std::uint32_t type = 0;
    std::span<const std::uint8_t> data;
    std::size_t count = 0, stride = 0;
};
Elements elements(const Meta& meta, std::span<const std::uint8_t> data, const Structure& structure,
                  std::string_view name) {
    auto field = member(structure, name, array_type);
    if (!field) return {};
    Elements result;
    result.count = array_count(data, *field);
    if (!result.count) return result;
    switch (field->element) {
    case hash_type: result.stride = 4; break;
    case pointer_type: result.stride = 8; break;
    case structure_type:
        result.stride = meta.structure(field->element_reference).size;
        result.type = field->element_reference;
        break;
    default:
        throw std::runtime_error(std::format("map member {} has unsupported elements {:#04x}", name, field->element));
    }
    if (!result.stride) throw std::runtime_error(std::format("map member {} has empty elements", name));
    auto [block, list] = meta.resolve(at<std::uint32_t>(data, field->offset));
    (void)block;
    if (list.size() / result.stride < result.count)
        throw std::runtime_error(std::format("map member {} is truncated", name));
    result.data = list.first(result.count * result.stride);
    return result;
}
std::vector<std::uint32_t> hashes(const Meta& meta, std::span<const std::uint8_t> data, const Structure& structure,
                                  std::string_view name) {
    auto list = elements(meta, data, structure, name);
    if (list.count && list.stride != 4)
        throw std::runtime_error(std::format("map member {} is not a hash array", name));
    std::vector<std::uint32_t> result;
    for (std::size_t i = 0; i < list.count; ++i) result.push_back(at<std::uint32_t>(list.data, i * 4));
    return result;
}
// Instances of an array of structures (element structure info, element bytes).
std::vector<std::pair<const Structure*, std::span<const std::uint8_t>>>
records(const Meta& meta, std::span<const std::uint8_t> data, const Structure& structure, std::string_view name) {
    auto list = elements(meta, data, structure, name);
    std::vector<std::pair<const Structure*, std::span<const std::uint8_t>>> result;
    if (!list.count) return result;
    if (list.stride == 8) {
        for (std::size_t i = 0; i < list.count; ++i) {
            auto [type, record] = meta.resolve(at<std::uint32_t>(list.data, i * 8));
            const auto& info = meta.structure(type);
            if (record.size() < info.size)
                throw std::runtime_error(std::format("map member {} element {} is truncated", name, i));
            result.emplace_back(&info, record.first(info.size));
        }
        return result;
    }
    if (!list.type) throw std::runtime_error(std::format("map member {} is not a structure array", name));
    const auto& info = meta.structure(list.type);
    for (std::size_t i = 0; i < list.count; ++i)
        result.emplace_back(&info, list.data.subspan(i * list.stride, list.stride));
    return result;
}
std::string hex(std::uint32_t value) { return std::format("{:#010x}", value); }
MloInstance mlo_instance(const Meta& meta, const Structure& info, std::span<const std::uint8_t> entity) {
    MloInstance result;
    result.archetype = scalar(entity, info, "archetypeName");
    result.position = vector(entity, info, "position");
    auto rotation = member(info, "rotation", vector4_type);
    if (!rotation) throw std::runtime_error("map interior instance lacks rotation");
    for (int i = 0; i < 4; ++i) result.rotation[i] = at<float>(entity, rotation->offset + 4 * i);
    for (auto v : result.rotation)
        if (!std::isfinite(v)) throw std::runtime_error("map interior rotation is not finite");
    result.exit_portals = scalar(entity, info, "numExitPortals", false);
    result.group = scalar(entity, info, "groupId", false);
    result.default_sets = hashes(meta, entity, info, "defaultEntitySets");
    return result;
}
std::array<float, 4> normalized(std::array<float, 4> q) {
    auto length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (length > 0)
        for (auto& v : q) v /= length;
    return q;
}
}  // namespace
std::uint32_t joaat(std::string_view text) {
    std::uint32_t hash = 0;
    for (unsigned char c : text) {
        hash += c;
        hash += hash << 10;
        hash ^= hash >> 6;
    }
    hash += hash << 3;
    hash ^= hash >> 11;
    hash += hash << 15;
    return hash;
}
std::uint32_t name_hash(std::string_view text) { return joaat(lower_ascii(text)); }
bool Box::contains(const Box& inner) const {
    constexpr float tolerance = 0.01f;
    for (int i = 0; i < 3; ++i)
        if (inner.min[i] < min[i] - tolerance || inner.max[i] > max[i] + tolerance) return false;
    return true;
}
bool Box::same(const Box& other) const { return contains(other) && other.contains(*this); }
Header read(std::span<const std::uint8_t> resource) {
    Meta meta(resource);
    const auto& [root_name, root] = meta.root();
    if (root_name != cmapdata) throw std::runtime_error("map resource root is not CMapData");
    const auto& info = meta.structure(cmapdata);
    if (root.size() < info.size) throw std::runtime_error("map resource CMapData block is truncated");
    Header header;
    header.name = scalar(root, info, "name");
    header.parent = scalar(root, info, "parent");
    header.flags = scalar(root, info, "flags");
    header.content_flags = scalar(root, info, "contentFlags");
    header.streaming = {vector(root, info, "streamingExtentsMin"), vector(root, info, "streamingExtentsMax")};
    header.entities = {vector(root, info, "entitiesExtentsMin"), vector(root, info, "entitiesExtentsMax")};
    if (auto entities = member(info, "entities", array_type)) {
        header.entities_count = array_count(root, *entities);
        if (header.entities_count) {
            auto [name, list] = meta.resolve(at<std::uint32_t>(root, entities->offset));
            (void)name;
            for (std::size_t i = 0; i < header.entities_count; ++i) {
                auto [type, entity] = meta.resolve(at<std::uint32_t>(list, i * 8));
                if (type == cmloinstancedef) {
                    ++header.mlo_instances;
                    const auto& mlo = meta.structure(cmloinstancedef);
                    if (entity.size() < mlo.size)
                        throw std::runtime_error(std::format("map interior instance {} is truncated", i));
                    header.mlos.push_back(mlo_instance(meta, mlo, entity.first(mlo.size)));
                } else if (type != centitydef)
                    throw std::runtime_error(std::format("map entity {} has unsupported type {}", i, hex(type)));
            }
        }
    }
    // Members whose live removal/creation is not verified for a replacement switch.
    for (auto name : {"containerLods", "boxOccluders", "occludeModels"})
        if (auto field = member(info, name, array_type); field && array_count(root, *field))
            header.unsupported.emplace_back(name, array_count(root, *field));
    for (auto name : {"instancedData", "LODLightsSOA", "DistantLODLightsSOA"}) {
        auto field = member(info, name, structure_type);
        if (!field) continue;
        const auto& nested = meta.structure(field->reference);
        if (field->offset > root.size() || root.size() - field->offset < nested.size)
            throw std::runtime_error(std::format("map member {} is truncated", name));
        auto inside = root.subspan(field->offset, nested.size);
        std::size_t count = 0;
        for (const auto& [hash, inner] : nested.members)
            if (inner.type == array_type) count += array_count(inside, inner);
        if (count) header.unsupported.emplace_back(name, count);
    }
    return header;
}
Bytes script_managed(std::span<const std::uint8_t> resource) {
    Meta meta(resource);
    const auto& [root_name, root] = meta.root();
    if (root_name != cmapdata) throw std::runtime_error("map resource root is not CMapData");
    auto field = member(meta.structure(cmapdata), "flags");
    if (!field) throw std::runtime_error("map resource lacks flags");
    auto data = meta.data();
    auto offset = meta.offset_of(root) + field->offset;
    if (offset + 4 > data.size()) throw std::runtime_error("map resource flags are out of range");
    std::uint32_t flags;
    std::memcpy(&flags, data.data() + offset, 4);
    flags |= 1;
    std::memcpy(data.data() + offset, &flags, 4);
    Bytes result(resource.begin(), resource.begin() + 16);
    auto payload = deflate(data);
    result.insert(result.end(), payload.begin(), payload.end());
    return result;
}
std::string file_refusal(const Header& header, bool interior) {
    if (header.flags & 1) return "script-managed map (IPL) switches only after a restart";
    if (header.flags & ~1u) return std::format("map flags {:#x} switch only after a restart", header.flags);
    auto allowed = live_content_flags | (interior ? 0x8u : 0u);
    if (header.content_flags & ~allowed)
        return std::format(
            "map content flags {:#x} (interiors, occluders, lights or instances) switch only after a restart",
            header.content_flags);
    if (interior ? header.mlo_instances != 1 : header.mlo_instances != 0)
        return interior ? std::format("map places {} interiors; only one MLO instance per map can switch",
                                      header.mlo_instances)
                        : std::string("map places interiors (MLO instances)");
    if (!header.unsupported.empty())
        return std::format("map contains {} ({}), which switches only after a restart",
                           header.unsupported.front().first, header.unsupported.front().second);
    return {};
}
std::string definition_refusal(const Definition& def, bool interior) {
    if ((def.flags & 0xc00) != 0x800) return "map definition is not initialised";
    if (def.flags & 0x100) return "script-managed map (IPL group) switches only after a restart";
    if ((def.flags & 0x200) && !interior) return "map belongs to an interior list";
    if (def.flags & 0x4000) return "map is flagged as a special (flags&2) map";
    if (def.swapped) return "map is part of an IPL swap";
    auto allowed = live_content_flags | (interior ? 0x8u : 0u);
    if (def.content_flags & ~allowed)
        return std::format(
            "map content flags {:#x} (interiors, occluders, lights or instances) switch only after a restart",
            def.content_flags);
    return {};
}
std::string instance_refusal(const MloInstance& current, const MloInstance& next) {
    if (current.archetype != next.archetype)
        return std::format("interior archetype changes ({} -> {})", hex(current.archetype), hex(next.archetype));
    for (int i = 0; i < 3; ++i)
        if (std::fabs(current.position[i] - next.position[i]) > 0.001f) return "interior instance moves";
    auto a = normalized(current.rotation), b = normalized(next.rotation);
    for (int i = 0; i < 4; ++i)
        if (std::fabs(a[i] - b[i]) > 0.0001f) return "interior instance rotates";
    if (current.exit_portals != next.exit_portals)
        return std::format("interior exit portal count changes ({} -> {})", current.exit_portals, next.exit_portals);
    if (current.group != next.group) return "interior group changes";
    return {};
}
std::string switch_refusal(const Definition& def, const Header& header, const Header* previous) {
    // An existing interior: same single instance, extents frozen in the proxy.
    const bool interior = previous && (def.content_flags & 8) && previous->mlos.size() == 1;
    if (auto reason = definition_refusal(def, interior); !reason.empty()) return reason;
    if (auto reason = file_refusal(header, interior); !reason.empty()) return reason;
    if (header.parent != def.parent)
        return std::format("map parent changes ({} -> {})", hex(def.parent), hex(header.parent));
    if (header.content_flags != def.content_flags)
        return std::format("map content flags change ({:#x} -> {:#x})", def.content_flags, header.content_flags);
    if (bool(header.flags & 2) != bool(def.flags & 0x4000)) return "map flags change";
    if (!def.streaming.contains(header.streaming)) return "map streaming extents grow beyond the loaded definition";
    if (!def.entities.contains(header.entities)) return "map entity extents grow beyond the loaded definition";
    if (interior) {
        if (auto reason = instance_refusal(previous->mlos.front(), header.mlos.front()); !reason.empty()) return reason;
        if (!previous->entities.same(header.entities))
            return "interior map entity extents change (frozen in the interior proxy)";
    }
    return {};
}
Types read_types(std::span<const std::uint8_t> resource) {
    Meta meta(resource);
    const auto& [root_name, root] = meta.root();
    if (root_name != joaat("CMapTypes")) throw std::runtime_error("type resource root is not CMapTypes");
    const auto& info = meta.structure(root_name);
    if (root.size() < info.size) throw std::runtime_error("type resource CMapTypes block is truncated");
    Types types;
    types.name = scalar(root, info, "name", false);
    const auto mlo = joaat("CMloArchetypeDef");
    for (const auto& [structure, record] : records(meta, root, info, "archetypes")) {
        Archetype archetype;
        archetype.name = scalar(record, *structure, "name");
        archetype.mlo = meta.find_structure(mlo) == structure;
        if (archetype.mlo) {
            for (const auto& [portal_info, portal] : records(meta, record, *structure, "portals"))
                if (!scalar(portal, *portal_info, "roomFrom") || !scalar(portal, *portal_info, "roomTo"))
                    ++archetype.exit_portals;
            for (const auto& [set_info, set] : records(meta, record, *structure, "entitySets"))
                archetype.entity_sets.push_back(scalar(set, *set_info, "name"));
        }
        types.archetypes.push_back(std::move(archetype));
    }
    return types;
}
std::string types_refusal(const Types& current, const Types& next) {
    std::map<std::uint32_t, const Archetype*> before, after;
    for (const auto& a : current.archetypes) before[a.name] = &a;
    for (const auto& a : next.archetypes) after[a.name] = &a;
    for (const auto& [name, a] : before) {
        auto found = after.find(name);
        if (found == after.end()) return std::format("type file removes archetype {}", hex(name));
        if (a->mlo != found->second->mlo)
            return std::format("archetype {} changes between interior and object", hex(name));
        if (a->mlo && a->exit_portals != found->second->exit_portals)
            return std::format("interior {} exit portal count changes ({} -> {})", hex(name), a->exit_portals,
                               found->second->exit_portals);
    }
    for (const auto& [name, a] : after)
        if (!before.contains(name)) return std::format("type file adds archetype {}", hex(name));
    return {};
}
namespace {
// ---- PSO (big-endian sections PSIN data, PMAP blocks, PSCH structure infos; the binary layout CodeWalker's PsoFile
// reads). Only what a CPackFileMetaData needs: structures, hash strings (type 11, subtype 7/8), structure arrays and
// hash arrays (type 13 subtype 0: {u32 pointer = block | offset << 12, u32, u16 count, u16 capacity, u32}).
std::uint32_t be32(std::span<const std::uint8_t> bytes, std::size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 4) throw std::runtime_error("PSO field is out of range");
    return std::uint32_t(bytes[offset]) << 24 | std::uint32_t(bytes[offset + 1]) << 16 |
           std::uint32_t(bytes[offset + 2]) << 8 | bytes[offset + 3];
}
std::uint16_t be16(std::span<const std::uint8_t> bytes, std::size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 2) throw std::runtime_error("PSO field is out of range");
    return static_cast<std::uint16_t>(bytes[offset] << 8 | bytes[offset + 1]);
}
constexpr std::uint8_t pso_string = 11, pso_structure = 12, pso_array = 13;
struct PsoEntry {
    std::uint32_t name;
    std::uint8_t type, subtype;
    std::uint16_t offset;
    std::uint32_t reference;
};
struct PsoStructure {
    std::uint32_t length = 0;
    std::vector<PsoEntry> entries;
};
class Pso {
    std::span<const std::uint8_t> data_;
    std::vector<std::pair<std::uint32_t, std::span<const std::uint8_t>>> blocks_;
    std::map<std::uint32_t, PsoStructure> structures_;
    std::size_t root_ = 0;

public:
    explicit Pso(std::span<const std::uint8_t> bytes) {
        std::span<const std::uint8_t> map, schema;
        for (std::size_t at = 0; at + 8 <= bytes.size();) {
            auto ident = be32(bytes, at), length = be32(bytes, at + 4);
            if (length < 8 || length > bytes.size() - at) throw std::runtime_error("PSO section is truncated");
            auto section = bytes.subspan(at, length);
            if (ident == 0x5053494e)
                data_ = section;  // PSIN
            else if (ident == 0x504d4150)
                map = section;  // PMAP
            else if (ident == 0x50534348)
                schema = section;  // PSCH
            at += length;
        }
        if (data_.empty() || map.empty() || schema.empty())
            throw std::runtime_error("PSO lacks its data, map or schema section");
        root_ = be32(map, 8);
        auto count = be16(map, 12);
        for (unsigned i = 0; i < count; ++i) {
            auto name = be32(map, 16 + 16 * i), offset = be32(map, 20 + 16 * i), length = be32(map, 28 + 16 * i);
            if (offset > data_.size() || length > data_.size() - offset)
                throw std::runtime_error("PSO block is out of range");
            blocks_.emplace_back(name, data_.subspan(offset, length));
        }
        if (!root_ || root_ > blocks_.size()) throw std::runtime_error("PSO root block is missing");
        auto infos = be32(schema, 8);
        if (infos > 4096) throw std::runtime_error("PSO schema is too large");
        for (unsigned i = 0; i < infos; ++i) {
            auto name = be32(schema, 12 + 8 * i), offset = be32(schema, 16 + 8 * i);
            auto head = be32(schema, offset);
            if (head >> 24) continue;  // enum info
            if ((head >> 16) & 0xff) throw std::runtime_error("PSO structure info has an unsupported layout");
            PsoStructure structure;
            structure.length = be32(schema, offset + 4);
            for (unsigned e = 0; e < (head & 0xffff); ++e) {
                auto entry = offset + 12 + 12 * e;
                auto packed = be32(schema, entry + 4);
                structure.entries.push_back({be32(schema, entry), static_cast<std::uint8_t>(packed >> 24),
                                             static_cast<std::uint8_t>(packed >> 16),
                                             static_cast<std::uint16_t>(packed), be32(schema, entry + 8)});
            }
            structures_[name] = std::move(structure);
        }
    }
    std::pair<std::uint32_t, std::span<const std::uint8_t>> root() const { return blocks_[root_ - 1]; }
    const PsoStructure& structure(std::uint32_t name) const {
        auto found = structures_.find(name);
        if (found == structures_.end()) throw std::runtime_error("PSO structure info is missing");
        return found->second;
    }
    static const PsoEntry* member(const PsoStructure& structure, std::uint32_t name) {
        for (const auto& entry : structure.entries)
            if (entry.name == name && entry.name != 0x100) return &entry;
        return nullptr;
    }
    // Elements of an array member: their info entry and the bytes of each element.
    std::pair<const PsoEntry*, std::vector<std::span<const std::uint8_t>>>
    elements(const PsoStructure& structure, std::span<const std::uint8_t> record, std::uint32_t name) const {
        auto field = member(structure, name);
        if (!field) return {nullptr, {}};
        if (field->type != pso_array || field->subtype != 0 || field->reference >= structure.entries.size())
            throw std::runtime_error("PSO array member has an unsupported layout");
        const auto* info = &structure.entries[field->reference];
        auto pointer = be32(record, field->offset);
        auto count = be16(record, field->offset + 8);
        std::vector<std::span<const std::uint8_t>> result;
        // Empty arrays may name element structures the schema leaves out.
        if (!count) return {info, result};
        std::size_t size = info->type == pso_structure ? this->structure(info->reference).length
                           : info->type == pso_string  ? 4
                                                       : 0;
        if (!size) throw std::runtime_error("PSO array element type is unsupported");
        auto block = pointer & 0xfff, offset = pointer >> 12;
        if (!block || block > blocks_.size()) throw std::runtime_error("PSO array points outside the blocks");
        auto bytes = blocks_[block - 1].second;
        if (offset > bytes.size() || std::size_t(count) * size > bytes.size() - offset)
            throw std::runtime_error("PSO array is out of range");
        for (unsigned i = 0; i < count; ++i) result.push_back(bytes.subspan(offset + i * size, size));
        return {info, result};
    }
    static std::uint32_t hash(const PsoStructure& structure, std::span<const std::uint8_t> record, std::uint32_t name) {
        auto field = member(structure, name);
        if (!field || field->type != pso_string || (field->subtype != 7 && field->subtype != 8))
            throw std::runtime_error("PSO hash member is missing");
        return be32(record, field->offset);
    }
    std::vector<std::uint32_t> hashes(const PsoStructure& structure, std::span<const std::uint8_t> record,
                                      std::uint32_t name) const {
        auto [info, items] = elements(structure, record, name);
        std::vector<std::uint32_t> result;
        if (!info) return result;
        if (info->type != pso_string || (info->subtype != 7 && info->subtype != 8))
            throw std::runtime_error("PSO hash array has an unsupported element");
        for (auto item : items) result.push_back(be32(item, 0));
        return result;
    }
};
Manifest read_pso_manifest(std::span<const std::uint8_t> bytes) {
    Pso pso(bytes);
    auto [root_name, root] = pso.root();
    if (root_name != joaat("CPackFileMetaData")) throw std::runtime_error("manifest root is not CPackFileMetaData");
    const auto& info = pso.structure(root_name);
    if (root.size() < info.length) throw std::runtime_error("manifest block is truncated");
    Manifest manifest;
    auto each = [&](std::string_view array,
                    const std::function<void(const PsoStructure&, std::span<const std::uint8_t>)>& visit) {
        auto [element, items] = pso.elements(info, root, joaat(array));
        if (!element || items.empty()) return;
        if (element->type != pso_structure) throw std::runtime_error("PSO manifest array is not a structure array");
        const auto& structure = pso.structure(element->reference);
        for (auto item : items) visit(structure, item);
    };
    each("MapDataGroups", [&](const PsoStructure& s, std::span<const std::uint8_t> r) {
        manifest.map_groups.push_back({Pso::hash(s, r, joaat("Name")), pso.hashes(s, r, joaat("Bounds"))});
    });
    each("Interiors", [&](const PsoStructure& s, std::span<const std::uint8_t> r) {
        manifest.interiors.push_back({Pso::hash(s, r, joaat("Name")), pso.hashes(s, r, joaat("Bounds"))});
    });
    each("imapDependencies", [&](const PsoStructure& s, std::span<const std::uint8_t> r) {
        manifest.map_types.emplace_back(Pso::hash(s, r, joaat("imapName")),
                                        std::vector<std::uint32_t>{Pso::hash(s, r, joaat("itypName"))});
    });
    each("imapDependencies_2", [&](const PsoStructure& s, std::span<const std::uint8_t> r) {
        manifest.map_types.emplace_back(Pso::hash(s, r, joaat("imapName")), pso.hashes(s, r, joaat("itypDepArray")));
    });
    each("itypDependencies_2", [&](const PsoStructure& s, std::span<const std::uint8_t> r) {
        manifest.type_parents.emplace_back(Pso::hash(s, r, joaat("itypName")), pso.hashes(s, r, joaat("itypDepArray")));
    });
    if (Pso::member(info, joaat("HDTxdBindingArray")))
        manifest.hd_bindings = pso.elements(info, root, joaat("HDTxdBindingArray")).second.size();
    return manifest;
}
}  // namespace
Manifest read_manifest(std::span<const std::uint8_t> resource) {
    // Rockstar's own and some exported manifests are PSO ("PSIN") instead of an RSC7 META resource.
    if (resource.size() >= 4 && resource[0] == 'P' && resource[1] == 'S' && resource[2] == 'I' && resource[3] == 'N')
        return read_pso_manifest(resource);
    Meta meta(resource);
    const auto& [root_name, root] = meta.root();
    if (root_name != joaat("CPackFileMetaData")) throw std::runtime_error("manifest root is not CPackFileMetaData");
    const auto& info = meta.structure(root_name);
    if (root.size() < info.size) throw std::runtime_error("manifest block is truncated");
    Manifest manifest;
    for (const auto& [structure, record] : records(meta, root, info, "mapDataGroups"))
        manifest.map_groups.push_back({scalar(record, *structure, "Name"), hashes(meta, record, *structure, "Bounds")});
    for (const auto& [structure, record] : records(meta, root, info, "Interiors"))
        manifest.interiors.push_back({scalar(record, *structure, "Name"), hashes(meta, record, *structure, "Bounds")});
    for (const auto& [structure, record] : records(meta, root, info, "imapDependencies"))
        manifest.map_types.emplace_back(scalar(record, *structure, "imapName"),
                                        std::vector<std::uint32_t>{scalar(record, *structure, "itypName")});
    for (const auto& [structure, record] : records(meta, root, info, "imapDependencies_2"))
        manifest.map_types.emplace_back(scalar(record, *structure, "imapName"),
                                        hashes(meta, record, *structure, "itypDepArray"));
    for (const auto& [structure, record] : records(meta, root, info, "itypDependencies_2"))
        manifest.type_parents.emplace_back(scalar(record, *structure, "itypName"),
                                           hashes(meta, record, *structure, "itypDepArray"));
    if (auto field = member(info, "HDTxdBindingArray", array_type)) manifest.hd_bindings = array_count(root, *field);
    return manifest;
}
}  // namespace sandloader::map_data
namespace sandloader::map_data {
namespace {
// Bound file vtable words (FiveFury Bounds/BoundHeaders.cs): they only tell the editions apart; the game ignores them.
constexpr std::array<std::uint32_t, 20> legacy_bound_words{0x4062E108, 0x4062BE78, 0x4062DD58, 0x40630048, 0x40629678,
                                                           0x4062F268, 0x4062FAB8, 0x4062BAA8, 0x4062FE48, 0x4062BD48,
                                                           0x4062D258, 0x40629AA8, 0x40630118, 0x4062DE88, 0x4062B678,
                                                           0x4062DE78, 0x4062DD48, 0x40630408, 0x4062F258, 0x4062B5D8};
constexpr std::array<std::uint32_t, 9> enhanced_bound_words{0x406B2328, 0x406B1868, 0x406B1F48, 0x406B24E8, 0x406B2400,
                                                            0x406B2020, 0x406B2130, 0x406B1940, 0x406B2250};
}  // namespace
Bounds read_bounds(std::span<const std::uint8_t> resource) {
    if (resource.size() < 16 || at<std::uint32_t>(resource, 0) != rsc7)
        throw std::runtime_error("collision is not an RSC7 resource");
    Bounds result;
    result.version = at<std::uint32_t>(resource, 4);
    auto system = pages(at<std::uint32_t>(resource, 8)), graphics = pages(at<std::uint32_t>(resource, 12));
    if (!system || system > 64 * 1024 * 1024 || graphics > 64 * 1024 * 1024)
        throw std::runtime_error("collision resource page sizes are invalid");
    auto data = inflate(resource.subspan(16), system + graphics);
    if (data.size() < system) throw std::runtime_error("collision resource system pages are truncated");
    std::span<const std::uint8_t> pages_(data.data(), system);
    // Bounds live in the system pages (0x5xxxxxxx resource pointers).
    auto resolve = [&](std::uint64_t pointer, std::size_t length) {
        if ((pointer >> 32) || (pointer >> 28) != 5)
            throw std::runtime_error("collision pointer is not a system resource pointer");
        auto offset = static_cast<std::size_t>(pointer & 0x0fffffff);
        if (offset > pages_.size() || pages_.size() - offset < length)
            throw std::runtime_error("collision pointer is out of range");
        return pages_.subspan(offset, length);
    };
    bool empty = true;
    // SetResource 0x93A450 grows the extents by both stored corners (+0x20 and +0x30) of each contributing bound.
    auto grow = [&](std::span<const std::uint8_t> bound) {
        for (std::size_t corner : {std::size_t(0x20), std::size_t(0x30)}) {
            std::array<float, 3> point{at<float>(bound, corner), at<float>(bound, corner + 4),
                                       at<float>(bound, corner + 8)};
            for (int i = 0; i < 3; ++i) {
                if (!std::isfinite(point[i])) throw std::runtime_error("collision box is not finite");
                result.box.min[i] = empty ? point[i] : std::min(result.box.min[i], point[i]);
                result.box.max[i] = empty ? point[i] : std::max(result.box.max[i], point[i]);
            }
            empty = false;
        }
    };
    auto root = resolve(0x50000000, 0x70);
    result.type = root[0x10];
    auto word = at<std::uint32_t>(root, 0);
    if (std::find(legacy_bound_words.begin(), legacy_bound_words.end(), word) != legacy_bound_words.end())
        result.edition = BoundEdition::legacy;
    else if (std::find(enhanced_bound_words.begin(), enhanced_bound_words.end(), word) != enhanced_bound_words.end())
        result.edition = BoundEdition::enhanced;
    if (!result.composite()) {
        grow(root);
        return result;
    }
    auto composite = resolve(0x50000000, 0xb0);
    // CreatePhysicsInsts reads the count as a signed 16-bit value and skips null children.
    auto count = at<std::int16_t>(composite, 0xa2);
    auto slots = count > 0 ? static_cast<std::size_t>(count) : 0;
    if (!slots) return result;
    auto children = resolve(at<std::uint64_t>(composite, 0x70), 8 * slots);
    auto flag_pointer = at<std::uint64_t>(composite, 0x90);
    auto flags = flag_pointer ? resolve(flag_pointer, 8 * slots) : std::span<const std::uint8_t>{};
    bool typed = false, detailed = false, untyped = false;  // v15 / v14 / v16 of CreatePhysicsInsts
    for (std::size_t i = 0; i < slots; ++i) {
        auto pointer = at<std::uint64_t>(children, 8 * i);
        if (!pointer) continue;
        ++result.children;
        grow(resolve(pointer, 0x40));
        auto type = flags.empty() ? 0u : at<std::uint32_t>(flags, 8 * i);
        if (!type)
            untyped = true;
        else if (type != 2)
            typed = true;
        else
            detailed = true;
    }
    result.detail = typed ? 0 : detailed ? 1 : untyped ? 2 : 0;
    return result;
}
std::string bounds_refusal(const Bounds& next, const Bounds* current, const std::optional<Box>& extents) {
    if (next.version != bounds_version)
        return std::format("the collision resource version is {} (the game loads only version {})", next.version,
                           bounds_version);
    if (!next.composite())
        return std::format(
            "the collision root is bound type {}, not a composite (the game would create no collision from it)",
            next.type);
    if (current && current->detail != next.detail)
        return std::format("the collision detail class changes from {} to {} (child type flags; the game keeps the "
                           "class from startup)",
                           current->detail, next.detail);
    if (extents && next.children && !extents->contains(next.box))
        return std::format("the collision grows beyond its streaming box ({:.1f},{:.1f},{:.1f} .. "
                           "{:.1f},{:.1f},{:.1f}; the game keeps the box from startup)",
                           extents->min[0], extents->min[1], extents->min[2], extents->max[0], extents->max[1],
                           extents->max[2]);
    return {};
}
}  // namespace sandloader::map_data
