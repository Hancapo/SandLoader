#pragma once
// Synthetic RSC7 v2 META resources (YMAP, YTYP, _manifest.ymf) in the layout the game's parser tables record and
// map_data.cpp reads: system pages with the META directory, structure infos with their entries (an array's
// element info is a 0x100 entry the array references by index), and data blocks addressed by block pointers.
#include "sandloader/map_data.hpp"
#include "sandloader/rpf.hpp"
#include <cstring>

namespace meta_fixtures {
using sandloader::Bytes;
using sandloader::map_data::joaat;
using sandloader::map_data::name_hash;
template <class T>
void put(Bytes& b, std::size_t at, T v) {
    if (b.size() < at + sizeof(T)) b.resize(at + sizeof(T));
    std::memcpy(b.data() + at, &v, sizeof(T));
}
constexpr std::uint8_t u32 = 0x15, hash = 0x4a, vec3 = 0x33, vec4 = 0x34, array = 0x52, structure = 0x05,
                       pointer = 0x07;
struct Field {
    std::string name;
    std::uint32_t offset;
    std::uint8_t type;
    std::uint32_t reference = 0;
    std::uint8_t element = 0;
    std::uint32_t element_reference = 0;
};
struct Info {
    std::uint32_t name, size;
    std::vector<Field> fields;
};
// Block pointer: block number (1-based) in the low 12 bits, byte offset above.
inline std::uint32_t at(std::uint32_t block, std::uint32_t offset = 0) { return block | (offset << 12); }
inline void array_field(Bytes& data, std::size_t offset, std::uint32_t pointer, std::uint16_t count) {
    put<std::uint32_t>(data, offset, count ? pointer : 0);
    put<std::uint16_t>(data, offset + 8, count);
    put<std::uint16_t>(data, offset + 10, count);
}
struct Writer {
    std::vector<Info> infos;
    struct Block {
        std::uint32_t type;
        Bytes data;
    };
    std::vector<Block> blocks;
    std::uint32_t block(std::uint32_t type, Bytes data) {
        blocks.push_back({type, std::move(data)});
        return static_cast<std::uint32_t>(blocks.size());
    }
    // A block of u32 hashes, or of 8-byte block pointers.
    std::uint32_t hashes(const std::vector<std::uint32_t>& values) {
        Bytes data(std::max<std::size_t>(4 * values.size(), 4));
        for (std::size_t i = 0; i < values.size(); ++i) put(data, 4 * i, values[i]);
        return block(joaat("hash_array"), std::move(data));
    }
    std::uint32_t pointers(const std::vector<std::uint32_t>& values) {
        Bytes data(std::max<std::size_t>(8 * values.size(), 8));
        for (std::size_t i = 0; i < values.size(); ++i) put(data, 8 * i, values[i]);
        return block(joaat("rage__fwArchetypeDef_ptrs"), std::move(data));
    }
    Bytes build(std::uint32_t root) const {
        constexpr std::uint64_t base = 0x50000000;
        Bytes s(0x100);
        put<std::int32_t>(s, 0x1c, static_cast<std::int32_t>(root));
        std::size_t infos_at = 0x100, entries_at = infos_at + 32 * infos.size();
        std::vector<Bytes> entry_tables;
        for (const auto& info : infos) {
            Bytes table;
            std::size_t count = 0;
            for (const auto& field : info.fields) {
                if (field.type == array) {
                    put<std::uint32_t>(table, 16 * count, 0x100);
                    table.resize(16 * count + 16);
                    table[16 * count + 8] = field.element;
                    put<std::uint32_t>(table, 16 * count + 12, field.element_reference);
                    ++count;
                }
                put<std::uint32_t>(table, 16 * count, joaat(field.name));
                table.resize(16 * count + 16);
                put<std::uint32_t>(table, 16 * count + 4, field.offset);
                table[16 * count + 8] = field.type;
                put<std::uint32_t>(table, 16 * count + 12,
                                   field.type == array ? static_cast<std::uint32_t>(count - 1) : field.reference);
                ++count;
            }
            entry_tables.push_back(std::move(table));
        }
        std::size_t cursor = entries_at;
        for (std::size_t i = 0; i < infos.size(); ++i) {
            auto info = infos_at + 32 * i;
            put<std::uint32_t>(s, info, infos[i].name);
            put<std::uint64_t>(s, info + 0x10, base + cursor);
            put<std::uint32_t>(s, info + 0x18, infos[i].size);
            put<std::uint16_t>(s, info + 0x1e, static_cast<std::uint16_t>(entry_tables[i].size() / 16));
            if (s.size() < cursor + entry_tables[i].size()) s.resize(cursor + entry_tables[i].size());
            std::copy(entry_tables[i].begin(), entry_tables[i].end(), s.begin() + static_cast<std::ptrdiff_t>(cursor));
            cursor += entry_tables[i].size();
        }
        cursor = (cursor + 15) & ~std::size_t(15);
        auto list = cursor;
        cursor += 16 * blocks.size();
        put<std::uint64_t>(s, 0x20, base + infos_at);
        put<std::uint64_t>(s, 0x30, base + list);
        put<std::uint16_t>(s, 0x48, static_cast<std::uint16_t>(infos.size()));
        put<std::uint16_t>(s, 0x4c, static_cast<std::uint16_t>(blocks.size()));
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            cursor = (cursor + 15) & ~std::size_t(15);
            put<std::uint32_t>(s, list + 16 * i, blocks[i].type);
            put<std::uint32_t>(s, list + 16 * i + 4, static_cast<std::uint32_t>(blocks[i].data.size()));
            put<std::uint64_t>(s, list + 16 * i + 8, base + cursor);
            if (s.size() < cursor + blocks[i].data.size()) s.resize(cursor + blocks[i].data.size());
            std::copy(blocks[i].data.begin(), blocks[i].data.end(), s.begin() + static_cast<std::ptrdiff_t>(cursor));
            cursor += blocks[i].data.size();
        }
        unsigned shift = 0;
        while ((std::size_t(0x200) << shift) < s.size()) ++shift;
        s.resize(std::size_t(0x200) << shift);
        auto payload = sandloader::deflate_raw(s);
        Bytes resource(16);
        put<std::uint32_t>(resource, 0, 0x37435352);
        put<std::uint32_t>(resource, 4, 2);
        put<std::uint32_t>(resource, 8, (1u << 27) | shift);
        put<std::uint32_t>(resource, 12, 0);
        resource.insert(resource.end(), payload.begin(), payload.end());
        return resource;
    }
};
// ---- YMAP ----
struct Mlo {
    std::uint32_t archetype = 0, exit_portals = 1, group = 0;
    std::array<float, 3> position{1, 2, 3};
    std::array<float, 4> rotation{0, 0, 0, 1};
    std::vector<std::uint32_t> sets;
};
struct Map {
    std::string name = "test_map";
    std::uint32_t flags = 0, content = 1, parent = 0;
    std::array<float, 6> streaming{-10, -10, -10, 10, 10, 10}, entities{-5, -5, -5, 5, 5, 5};
    unsigned entities_count = 2, occluders = 0, lights = 0;
    std::vector<Mlo> mlos;
    bool root_is_map = true, structure_info = true, mlo_info = true;
};
inline Bytes ymap(const Map& m) {
    Writer w;
    w.infos.push_back({m.structure_info ? sandloader::map_data::cmapdata : joaat("Other"),
                       512,
                       {{"name", 8, hash},
                        {"parent", 12, hash},
                        {"flags", 16, u32},
                        {"contentFlags", 20, u32},
                        {"streamingExtentsMin", 32, vec3},
                        {"streamingExtentsMax", 48, vec3},
                        {"entitiesExtentsMin", 64, vec3},
                        {"entitiesExtentsMax", 80, vec3},
                        {"entities", 96, array, 0, pointer},
                        {"boxOccluders", 128, array, 0, structure, joaat("CBoxOccluder")},
                        {"LODLightsSOA", 256, structure, joaat("CLODLight")}}});
    w.infos.push_back({joaat("CLODLight"), 136, {{"direction", 0, array, 0, hash}}});
    w.infos.push_back({joaat("CBoxOccluder"), 16, {}});
    w.infos.push_back({sandloader::map_data::centitydef,
                       128,
                       {{"archetypeName", 8, hash}, {"position", 32, vec3}, {"rotation", 48, vec4}}});
    if (m.mlo_info)
        w.infos.push_back({sandloader::map_data::cmloinstancedef,
                           160,
                           {{"archetypeName", 8, hash},
                            {"position", 32, vec3},
                            {"rotation", 48, vec4},
                            {"groupId", 128, u32},
                            {"defaultEntitySets", 136, array, 0, hash},
                            {"numExitPortals", 152, u32}}});
    Bytes root(512);
    w.block(m.root_is_map ? sandloader::map_data::cmapdata : joaat("Other"), {});
    put(root, 8, name_hash(m.name));
    put(root, 12, m.parent);
    put(root, 16, m.flags);
    put(root, 20, m.content);
    for (int i = 0; i < 3; ++i) {
        put(root, 32 + 4 * i, m.streaming[i]);
        put(root, 48 + 4 * i, m.streaming[3 + i]);
        put(root, 64 + 4 * i, m.entities[i]);
        put(root, 80 + 4 * i, m.entities[3 + i]);
    }
    std::vector<std::uint32_t> list;
    for (unsigned i = 0; i < m.entities_count; ++i) {
        Bytes entity(128);
        put(entity, 8, joaat("prop" + std::to_string(i)));
        list.push_back(at(w.block(sandloader::map_data::centitydef, std::move(entity))));
    }
    for (const auto& mlo : m.mlos) {
        Bytes entity(160);
        put(entity, 8, mlo.archetype);
        for (int i = 0; i < 3; ++i) put(entity, 32 + 4 * i, mlo.position[i]);
        for (int i = 0; i < 4; ++i) put(entity, 48 + 4 * i, mlo.rotation[i]);
        put(entity, 128, mlo.group);
        put(entity, 152, mlo.exit_portals);
        if (!mlo.sets.empty())
            array_field(entity, 136, at(w.hashes(mlo.sets)), static_cast<std::uint16_t>(mlo.sets.size()));
        list.push_back(at(w.block(sandloader::map_data::cmloinstancedef, std::move(entity))));
    }
    if (!list.empty()) array_field(root, 96, at(w.pointers(list)), static_cast<std::uint16_t>(list.size()));
    if (m.occluders)
        array_field(root, 128, at(w.block(joaat("CBoxOccluder"), Bytes(16 * m.occluders))),
                    static_cast<std::uint16_t>(m.occluders));
    if (m.lights)
        array_field(root, 256, at(w.hashes(std::vector<std::uint32_t>(m.lights, 1))),
                    static_cast<std::uint16_t>(m.lights));
    w.blocks[0].data = std::move(root);
    return w.build(1);
}
// ---- YTYP ----
struct Archetype {
    std::string name;
    bool mlo = false;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> portals;  // roomFrom, roomTo
    std::vector<std::string> sets;
};
inline Bytes ytyp(const std::string& name, const std::vector<Archetype>& archetypes) {
    Writer w;
    w.infos.push_back({joaat("CMapTypes"), 64, {{"archetypes", 8, array, 0, pointer}, {"name", 32, hash}}});
    w.infos.push_back({joaat("CBaseArchetypeDef"), 144, {{"name", 88, hash}}});
    w.infos.push_back({joaat("CMloArchetypeDef"),
                       240,
                       {{"name", 88, hash},
                        {"portals", 176, array, 0, structure, joaat("CMloPortalDef")},
                        {"entitySets", 192, array, 0, structure, joaat("CMloEntitySet")}}});
    w.infos.push_back({joaat("CMloPortalDef"), 64, {{"roomFrom", 0, u32}, {"roomTo", 4, u32}}});
    w.infos.push_back({joaat("CMloEntitySet"), 48, {{"name", 0, hash}}});
    Bytes root(64);
    w.block(joaat("CMapTypes"), {});
    put(root, 32, name_hash(name));
    std::vector<std::uint32_t> list;
    for (const auto& a : archetypes) {
        Bytes record(a.mlo ? 240 : 144);
        put(record, 88, name_hash(a.name));
        if (a.mlo) {
            if (!a.portals.empty()) {
                Bytes portals(64 * a.portals.size());
                for (std::size_t i = 0; i < a.portals.size(); ++i) {
                    put(portals, 64 * i, a.portals[i].first);
                    put(portals, 64 * i + 4, a.portals[i].second);
                }
                array_field(record, 176, at(w.block(joaat("CMloPortalDef"), std::move(portals))),
                            static_cast<std::uint16_t>(a.portals.size()));
            }
            if (!a.sets.empty()) {
                Bytes sets(48 * a.sets.size());
                for (std::size_t i = 0; i < a.sets.size(); ++i) put(sets, 48 * i, name_hash(a.sets[i]));
                array_field(record, 192, at(w.block(joaat("CMloEntitySet"), std::move(sets))),
                            static_cast<std::uint16_t>(a.sets.size()));
            }
        }
        list.push_back(at(w.block(joaat(a.mlo ? "CMloArchetypeDef" : "CBaseArchetypeDef"), std::move(record))));
    }
    if (!list.empty()) array_field(root, 8, at(w.pointers(list)), static_cast<std::uint16_t>(list.size()));
    w.blocks[0].data = std::move(root);
    return w.build(1);
}
// ---- _manifest.ymf ----
struct Manifest {
    std::vector<std::pair<std::string, std::vector<std::string>>> map_types, groups, interiors, type_parents;
    unsigned hd_bindings = 0;
};
inline Bytes manifest(const Manifest& m) {
    Writer w;
    w.infos.push_back({joaat("CPackFileMetaData"),
                       96,
                       {{"mapDataGroups", 0, array, 0, structure, joaat("CMapDataGroup")},
                        {"HDTxdBindingArray", 16, array, 0, structure, joaat("CHDTxdAssetBinding")},
                        {"imapDependencies_2", 48, array, 0, structure, joaat("CImapDependencies")},
                        {"itypDependencies_2", 64, array, 0, structure, joaat("CItypDependencies")},
                        {"Interiors", 80, array, 0, structure, joaat("CInteriorBoundsFiles")}}});
    w.infos.push_back({joaat("CMapDataGroup"), 64, {{"Name", 0, hash}, {"Bounds", 8, array, 0, hash}}});
    w.infos.push_back({joaat("CHDTxdAssetBinding"), 132, {}});
    w.infos.push_back({joaat("CImapDependencies"),
                       24,
                       {{"imapName", 0, hash}, {"manifestFlags", 4, u32}, {"itypDepArray", 8, array, 0, hash}}});
    w.infos.push_back({joaat("CItypDependencies"),
                       24,
                       {{"itypName", 0, hash}, {"manifestFlags", 4, u32}, {"itypDepArray", 8, array, 0, hash}}});
    w.infos.push_back({joaat("CInteriorBoundsFiles"), 24, {{"Name", 0, hash}, {"Bounds", 8, array, 0, hash}}});
    Bytes root(96);
    w.block(joaat("CPackFileMetaData"), {});
    auto records = [&](std::size_t field, std::uint32_t type, std::size_t size, std::size_t list_at,
                       const std::vector<std::pair<std::string, std::vector<std::string>>>& items) {
        if (items.empty()) return;
        Bytes data(size * items.size());
        for (std::size_t i = 0; i < items.size(); ++i) {
            put(data, size * i, name_hash(items[i].first));
            std::vector<std::uint32_t> names;
            for (const auto& n : items[i].second) names.push_back(name_hash(n));
            if (!names.empty())
                array_field(data, size * i + list_at, at(w.hashes(names)), static_cast<std::uint16_t>(names.size()));
        }
        array_field(root, field, at(w.block(type, std::move(data))), static_cast<std::uint16_t>(items.size()));
    };
    records(0, joaat("CMapDataGroup"), 64, 8, m.groups);
    records(48, joaat("CImapDependencies"), 24, 8, m.map_types);
    records(64, joaat("CItypDependencies"), 24, 8, m.type_parents);
    records(80, joaat("CInteriorBoundsFiles"), 24, 8, m.interiors);
    if (m.hd_bindings)
        array_field(root, 16, at(w.block(joaat("CHDTxdAssetBinding"), Bytes(132 * m.hd_bindings))),
                    static_cast<std::uint16_t>(m.hd_bindings));
    w.blocks[0].data = std::move(root);
    return w.build(1);
}
}  // namespace meta_fixtures
