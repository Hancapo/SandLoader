#include "sandloader/map_data.hpp"
#include "sandloader/rpf.hpp"
#include "meta_fixtures.hpp"
#include "ybn_fixtures.hpp"
#include <cmath>
#include <cstring>
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
using namespace sandloader;
using map_data::joaat;
namespace {
// Synthetic RSC7 v2 META CMapData in the layout the game's parser table records (0x14289B0E0).
using Fixture = meta_fixtures::Map;
Bytes build(const Fixture& f) { return meta_fixtures::ymap(f); }
map_data::Definition definition() {
    map_data::Definition def;
    def.flags = 0x2800;
    def.content_flags = 1;
    def.streaming = {{-20, -20, -20}, {20, 20, 20}};
    def.entities = {{-6, -6, -6}, {6, 6, 6}};
    return def;
}
template <class F>
bool throws(F f) {
    try {
        f();
    } catch (const std::exception&) { return true; }
    return false;
}
// Interiors: instance parsing, the served "off by default" flag and the same-instance rule (case ii-b).
void interiors() {
    meta_fixtures::Mlo instance;
    instance.archetype = map_data::name_hash("int_test");
    instance.exit_portals = 2;
    instance.group = 3;
    instance.rotation = {0, 0, 0.7071068f, 0.7071068f};
    instance.sets = {map_data::name_hash("set_a"), map_data::name_hash("set_b")};
    Fixture placed;
    placed.content = 9;
    placed.mlos = {instance};
    auto bytes = build(placed);
    auto header = map_data::read(bytes);
    CHECK(header.mlo_instances == 1 && header.mlos.size() == 1 && header.entities_count == 3);
    const auto& mlo = header.mlos.front();
    CHECK(mlo.archetype == map_data::name_hash("int_test") && mlo.exit_portals == 2 && mlo.group == 3);
    CHECK((mlo.position == std::array<float, 3>{1, 2, 3}) && mlo.rotation[3] > 0.7f && mlo.default_sets.size() == 2);
    // Ordinary live map rules keep refusing interiors; the interior form accepts exactly one instance.
    CHECK(map_data::file_refusal(header).find("interiors") != std::string::npos);
    CHECK(map_data::file_refusal(header, true).empty());
    Fixture two = placed;
    two.mlos = {instance, instance};
    CHECK(map_data::file_refusal(map_data::read(build(two)), true).find("2 interiors") != std::string::npos);

    // script_managed: only CMapData.flags changes (bit 0), deterministic, header kept.
    auto hidden = map_data::script_managed(bytes);
    auto again = map_data::script_managed(bytes);
    CHECK(hidden == again && std::equal(hidden.begin(), hidden.begin() + 16, bytes.begin()));
    auto served = map_data::read(hidden);
    CHECK(served.flags == 1 && served.content_flags == 9 && served.mlos.size() == 1 &&
          served.mlos.front().archetype == mlo.archetype);
    CHECK(served.entities.same(header.entities) && served.streaming.same(header.streaming) &&
          served.name == header.name);
    CHECK(map_data::script_managed(hidden) == map_data::script_managed(map_data::script_managed(hidden)));
    CHECK(map_data::read(map_data::script_managed(hidden)).flags == 1);
    CHECK(throws([] { map_data::script_managed(Bytes(8)); }));

    // Existing interior replaced: definition 0x200 and content 0x8 accepted only with the same instance.
    map_data::Definition def;
    def.flags = 0x2a00;
    def.content_flags = 9;
    def.streaming = {{-20, -20, -20}, {20, 20, 20}};
    def.entities = {{-6, -6, -6}, {6, 6, 6}};
    CHECK(!map_data::switch_refusal(def, header).empty());
    CHECK(map_data::switch_refusal(def, header, &header).empty());
    auto changed = [&](auto edit) {
        auto f = placed;
        edit(f);
        return map_data::switch_refusal(def, map_data::read(build(f)), &header);
    };
    CHECK(changed([](Fixture& f) {
              f.mlos[0].sets = {map_data::name_hash("set_c")};
          }).empty());  // entity sets may change
    CHECK(changed([](Fixture& f) { f.mlos[0].position[0] = 5; }).find("moves") != std::string::npos);
    CHECK(changed([](Fixture& f) { f.mlos[0].rotation = {0, 0, 0, 1}; }).find("rotates") != std::string::npos);
    CHECK(changed([](Fixture& f) { f.mlos[0].archetype = map_data::name_hash("int_other"); }).find("archetype") !=
          std::string::npos);
    CHECK(changed([](Fixture& f) { f.mlos[0].exit_portals = 3; }).find("exit portal") != std::string::npos);
    CHECK(changed([](Fixture& f) { f.mlos[0].group = 4; }).find("group") != std::string::npos);
    CHECK(changed([](Fixture& f) { f.entities = {-4, -5, -5, 5, 5, 5}; }).find("frozen") != std::string::npos);
    CHECK(changed([](Fixture& f) { f.mlos.clear(); }).find("0 interiors") != std::string::npos);
    CHECK(changed([](Fixture& f) { f.mlos.push_back(f.mlos[0]); }).find("interiors") != std::string::npos);
    CHECK(changed([](Fixture& f) { f.lights = 2; }).find("LODLights") != std::string::npos);
    // A scaled rotation is the same orientation (the proxy keeps it normalised).
    CHECK(changed([](Fixture& f) {
              for (auto& v : f.mlos[0].rotation) v *= 2;
          }).empty());
    auto scripted = def;
    scripted.flags |= 0x100;
    CHECK(map_data::switch_refusal(scripted, header, &header).find("script") != std::string::npos);
    Fixture no_info = placed;
    no_info.mlo_info = false;
    CHECK(throws([&] { map_data::read(build(no_info)); }));
}
void types_and_manifests() {
    using meta_fixtures::Archetype;
    std::vector<Archetype> list{{"chair"}, {"int_test", true, {{0, 1}, {1, 2}, {2, 0}}, {"set_a", "set_b"}}};
    auto types = map_data::read_types(meta_fixtures::ytyp("test_types", list));
    CHECK(types.name == map_data::name_hash("test_types") && types.archetypes.size() == 2);
    CHECK(!types.archetypes[0].mlo && types.archetypes[0].name == map_data::name_hash("chair"));
    CHECK(types.archetypes[1].mlo && types.archetypes[1].exit_portals == 2 &&
          types.archetypes[1].entity_sets.size() == 2);
    CHECK(map_data::types_refusal(types, types).empty());
    auto with = [&](auto edit) {
        auto copy = list;
        edit(copy);
        return map_data::types_refusal(types, map_data::read_types(meta_fixtures::ytyp("test_types", copy)));
    };
    CHECK(with([](std::vector<Archetype>& l) { l[1].sets = {"set_c"}; }).empty());
    CHECK(with([](std::vector<Archetype>& l) { l[1].portals.push_back({3, 1}); }).empty());  // inner portal only
    CHECK(with([](std::vector<Archetype>& l) { l[1].portals.push_back({0, 3}); }).find("exit portal") !=
          std::string::npos);
    CHECK(with([](std::vector<Archetype>& l) { l.pop_back(); }).find("removes") != std::string::npos);
    CHECK(with([](std::vector<Archetype>& l) { l.push_back({"lamp"}); }).find("adds") != std::string::npos);
    CHECK(with([](std::vector<Archetype>& l) { l[0].mlo = true; }).find("between interior and object") !=
          std::string::npos);
    CHECK(throws([] { map_data::read_types(meta_fixtures::ymap({})); }));

    meta_fixtures::Manifest m;
    m.map_types = {{"test_map", {"test_types"}}};
    m.groups = {{"test_map", {"test_shell"}}};
    m.interiors = {{"int_test", {"hi@int_test"}}};
    m.type_parents = {{"test_types", {"base_types"}}};
    auto manifest = map_data::read_manifest(meta_fixtures::manifest(m));
    CHECK(manifest.map_types.size() == 1 && manifest.map_types[0].first == map_data::name_hash("test_map"));
    CHECK(manifest.map_types[0].second == std::vector<std::uint32_t>{map_data::name_hash("test_types")});
    CHECK(manifest.map_groups.size() == 1 &&
          manifest.map_groups[0].bounds == std::vector<std::uint32_t>{map_data::name_hash("test_shell")});
    CHECK(manifest.interiors.size() == 1 && manifest.interiors[0].name == map_data::name_hash("int_test"));
    CHECK(manifest.type_parents.size() == 1 && !manifest.hd_bindings);
    m.hd_bindings = 2;
    CHECK(map_data::read_manifest(meta_fixtures::manifest(m)).hd_bindings == 2);
    CHECK(throws([] { map_data::read_manifest(meta_fixtures::ymap({})); }));
    CHECK(map_data::name_hash("Test_Map") == map_data::name_hash("test_map") &&
          map_data::name_hash("test_map") == joaat("test_map"));
}

// FiveFury.NET-written YMAPs (tests/convert-fixtures, generated by build.ps1 with the bridge): an
// independent META writer, so the reader is not only checked against this file's own builder.
void fivefury_fixtures(const fs::path& directory) {
    if (directory.empty() || !fs::exists(directory / "enhanced.ymap")) {
        std::cout << "FiveFury YMAP fixtures not built; skipped\n";
        return;
    }
    for (auto name : {"enhanced.ymap", "legacy.ymap"}) {
        auto header = map_data::read(read_loose(directory / name));
        CHECK(header.name == joaat("sandloader_map") && header.entities_count == 2 && !header.mlo_instances);
        CHECK(header.unsupported.empty() && header.parent == 0 && !(header.flags & 1));
        // The fixture writer leaves flags, content flags and extents at their zero defaults.
        CHECK(!header.flags && !header.content_flags && header.streaming.contains(header.entities) &&
              header.entities.contains(header.streaming));
        CHECK(map_data::file_refusal(header).empty());
    }
    // An independent writer's YTYP (base archetype plus an MLO archetype with one room, no portals).
    for (auto name : {"enhanced.ytyp", "legacy.ytyp"}) {
        auto types = map_data::read_types(read_loose(directory / name));
        CHECK(types.name == map_data::name_hash("sandloader_types") && types.archetypes.size() == 2);
        CHECK(!types.archetypes[0].mlo && types.archetypes[0].name == map_data::name_hash("prop_sandloader"));
        CHECK(types.archetypes[1].mlo && types.archetypes[1].name == map_data::name_hash("sandloader_interior"));
        CHECK(!types.archetypes[1].exit_portals && types.archetypes[1].entity_sets.empty());
        // The served "off by default" copy of an independent writer's map keeps everything else.
        auto map = read_loose(directory / (std::string(name).substr(0, std::string(name).find('.')) + ".ymap"));
        auto served = map_data::read(map_data::script_managed(map));
        CHECK(served.flags == 1 && served.name == map_data::read(map).name && served.entities_count == 2);
    }
    auto empty = map_data::read(read_loose(directory / "legacy-empty.ymap"));
    CHECK(empty.name == joaat("sandloader_empty") && !empty.entities_count);
    std::cout << "FiveFury-written YMAP/YTYP fixtures parsed\n";
}
bool close_to(const map_data::Box& box, std::array<float, 6> expected, float tolerance = 0.05f) {
    for (int i = 0; i < 3; ++i)
        if (std::fabs(box.min[i] - expected[i]) > tolerance || std::fabs(box.max[i] - expected[3 + i]) > tolerance)
            return false;
    return true;
}
// Phase 7: the .ybn header/extents reader against an independent writer (FiveFury.NET, both editions).
void fivefury_collisions(const fs::path& directory) {
    if (directory.empty() || !fs::exists(directory / "legacy.ybn")) {
        std::cout << "FiveFury YBN fixtures not built; skipped\n";
        return;
    }
    auto legacy = map_data::read_bounds(read_loose(directory / "legacy.ybn"));
    auto enhanced = map_data::read_bounds(read_loose(directory / "enhanced.ybn"));
    // Box child (-1,-1,0)..(1,1,2) and sphere child at (0,0,3) radius 1: the union of their own boxes.
    for (const auto& bounds : {legacy, enhanced}) {
        CHECK(bounds.version == 43 && bounds.composite() && bounds.children == 2);
        CHECK(close_to(bounds.box, {-1, -1, 0, 1, 1, 4}));
        CHECK(map_data::bounds_refusal(bounds, &legacy, bounds.box).empty());
    }
    CHECK(legacy.edition == map_data::BoundEdition::legacy && enhanced.edition == map_data::BoundEdition::enhanced);
    CHECK(legacy.detail == enhanced.detail && close_to(legacy.box,
                                                       {enhanced.box.min[0], enhanced.box.min[1], enhanced.box.min[2],
                                                        enhanced.box.max[0], enhanced.box.max[1], enhanced.box.max[2]},
                                                       0.f));
    if (!fs::exists(directory / "legacy-hd.ybn")) {
        std::cout << "FiveFury YBN detail/box fixtures not built; partly skipped\n";
        return;
    }
    for (auto name : {"legacy-hd.ybn", "enhanced-hd.ybn"}) {
        auto hd = map_data::read_bounds(read_loose(directory / name));
        CHECK(hd.composite() && hd.children == 1 && hd.detail == 1 && close_to(hd.box, {2, 3, 4, 5, 6, 7}));
        // Every child typed MapWeapon (2): the high-detail class; replacing a normal collision with it changes the class.
        CHECK(map_data::bounds_refusal(hd, &legacy, std::nullopt).find("detail class") != std::string::npos);
    }
    for (auto name : {"legacy-box.ybn", "enhanced-box.ybn"}) {
        auto box = map_data::read_bounds(read_loose(directory / name));
        CHECK(!box.composite() && box.type == 3 && close_to(box.box, {-2, -2, -2, 2, 2, 2}));
        CHECK(map_data::bounds_refusal(box, nullptr, std::nullopt).find("not a composite") != std::string::npos);
    }
    std::cout << "FiveFury-written YBN fixtures parsed (Legacy and Enhanced read the same)\n";
}
void collisions() {
    using ybn_fixtures::Child;
    using ybn_fixtures::Collision;
    Collision c;
    c.root = {-100, -100, -100, 100, 100, 100};  // a composite's own box is not what the game streams by
    c.children = {Child{{-5, -5, 0, 5, 5, 3}}, Child{{10, 0, 0, 12, 2, 2}}};
    auto bounds = map_data::read_bounds(ybn_fixtures::ybn(c));
    CHECK(bounds.version == 43 && bounds.composite() && bounds.children == 2 &&
          bounds.edition == map_data::BoundEdition::enhanced);
    CHECK(close_to(bounds.box, {-5, -5, 0, 12, 5, 3}, 0.f) && bounds.detail == 2);
    // Box class from the child type flags (CreatePhysicsInsts): 2 untyped, 1 only "2" (high detail), 0 otherwise.
    auto detail = [&](std::vector<std::uint32_t> flags, bool table = true) {
        Collision d;
        d.flags = table;
        d.children.clear();
        for (auto f : flags) d.children.push_back(Child{{0, 0, 0, 1, 1, 1}, f});
        return map_data::read_bounds(ybn_fixtures::ybn(d)).detail;
    };
    CHECK(detail({0, 0}) == 2 && detail({2, 2}) == 1 && detail({2, 0}) == 1 && detail({2, 0x10}) == 0 &&
          detail({0x8000001}) == 0 && detail({2}, false) == 2);
    CHECK(detail({}) == 0);
    // Null children are skipped (count and box).
    Collision holes = c;
    holes.children[1].null = true;
    auto sparse = map_data::read_bounds(ybn_fixtures::ybn(holes));
    CHECK(sparse.children == 1 && close_to(sparse.box, {-5, -5, 0, 5, 5, 3}, 0.f));
    // Other roots contribute their own box; the Legacy vtable word is recognised.
    Collision box;
    box.type = 3;
    box.word = 0x4062DD58;
    box.root = {1, 2, 3, 4, 5, 6};
    auto single = map_data::read_bounds(ybn_fixtures::ybn(box));
    CHECK(!single.composite() && single.type == 3 && close_to(single.box, {1, 2, 3, 4, 5, 6}, 0.f) &&
          single.edition == map_data::BoundEdition::legacy);
    Collision unknown = c;
    unknown.word = 0x12345678;
    CHECK(map_data::read_bounds(ybn_fixtures::ybn(unknown)).edition == map_data::BoundEdition::unknown);

    // Refusals: version, root type, class, growth beyond the slot box; an uninitialised slot box accepts any size.
    map_data::Box slot{{-6, -6, -1}, {13, 6, 4}};
    CHECK(map_data::bounds_refusal(bounds, &bounds, slot).empty());
    CHECK(map_data::bounds_refusal(bounds, nullptr, std::nullopt).empty());
    Collision old = c;
    old.version = 42;
    CHECK(
        map_data::bounds_refusal(map_data::read_bounds(ybn_fixtures::ybn(old)), nullptr, slot).find("version is 42") !=
        std::string::npos);
    CHECK(map_data::bounds_refusal(single, nullptr, std::nullopt).find("bound type 3, not a composite") !=
          std::string::npos);
    auto hd = bounds;
    hd.detail = 1;
    CHECK(map_data::bounds_refusal(hd, &bounds, slot).find("detail class changes from 2 to 1") != std::string::npos);
    Collision grown = c;
    grown.children[1].box = {10, 0, 0, 14, 2, 2};
    auto wide = map_data::read_bounds(ybn_fixtures::ybn(grown));
    CHECK(map_data::bounds_refusal(wide, &bounds, slot).find("grows beyond its streaming box") != std::string::npos);
    CHECK(map_data::bounds_refusal(wide, &bounds, std::nullopt).empty());
    Collision edge = c;
    edge.children[1].box = {10, 0, 0, 13.005f, 2, 2};  // editor float round trip
    CHECK(map_data::bounds_refusal(map_data::read_bounds(ybn_fixtures::ybn(edge)), &bounds, slot).empty());
    // A composite without children removes the collision: allowed (nothing grows).
    Collision empty = c;
    empty.children.clear();
    CHECK(map_data::bounds_refusal(map_data::read_bounds(ybn_fixtures::ybn(empty)), nullptr, slot).empty());

    // Unreadable resources throw (callers report restart-only).
    CHECK(throws([] { map_data::read_bounds(Bytes(8)); }));
    auto truncated = ybn_fixtures::ybn(c);
    truncated.resize(truncated.size() / 2);
    CHECK(throws([&] { map_data::read_bounds(truncated); }));
    auto not_rsc = ybn_fixtures::ybn(c);
    not_rsc[0] = 'X';
    CHECK(throws([&] { map_data::read_bounds(not_rsc); }));
}
}  // namespace
int main(int argc, char** argv) {
    try {
        fivefury_fixtures(argc > 1 ? fs::path(argv[1]) : fs::path());
        fivefury_collisions(argc > 1 ? fs::path(argv[1]) : fs::path());
        collisions();
        // Case-sensitive joaat matches the hashes in the game's parser tables.
        CHECK(joaat("CMapData") == 0xd3593fa6 && joaat("CEntityDef") == 0xce501483 &&
              joaat("CMloInstanceDef") == 0x09cc28be);
        CHECK(joaat("streamingExtentsMin") == 0xdd22821f && joaat("entitiesExtentsMax") == 0x6d074437 &&
              joaat("parent") == 0xa99c4651);

        auto simple = map_data::read(build({}));
        CHECK(simple.name == joaat("test_map") && simple.content_flags == 1 && simple.entities_count == 2 &&
              !simple.mlo_instances);
        CHECK(simple.streaming.min[0] == -10 && simple.entities.max[2] == 5 && simple.unsupported.empty());
        CHECK(map_data::file_refusal(simple).empty());
        CHECK(map_data::switch_refusal(definition(), simple).empty());

        // Refused content: interiors, occluders, LOD lights, script/special flags, content flags.
        Fixture mlo;
        mlo.mlos = {{}};
        CHECK(map_data::file_refusal(map_data::read(build(mlo))).find("interiors") != std::string::npos);
        Fixture occluded;
        occluded.occluders = 3;
        auto occluder = map_data::read(build(occluded));
        CHECK(occluder.unsupported.size() == 1 && occluder.unsupported[0].first == "boxOccluders" &&
              occluder.unsupported[0].second == 3);
        CHECK(!map_data::file_refusal(occluder).empty());
        Fixture lit;
        lit.lights = 4;
        CHECK(map_data::file_refusal(map_data::read(build(lit))).find("LODLightsSOA") != std::string::npos);
        Fixture script;
        script.flags = 1;
        CHECK(map_data::file_refusal(map_data::read(build(script))).find("script") != std::string::npos);
        Fixture special;
        special.flags = 2;
        CHECK(!map_data::file_refusal(map_data::read(build(special))).empty());
        Fixture interior;
        interior.content = 8;
        CHECK(!map_data::file_refusal(map_data::read(build(interior))).empty());
        Fixture physics;
        physics.content = 0x41;
        CHECK(map_data::file_refusal(map_data::read(build(physics))).empty());

        // Definition rules: initialised, not script/interior/special/swap, live content flags.
        auto def = definition();
        CHECK(map_data::definition_refusal(def).empty());
        auto uninitialised = def;
        uninitialised.flags = 0x2000;
        CHECK(!map_data::definition_refusal(uninitialised).empty());
        auto scripted = def;
        scripted.flags |= 0x100;
        CHECK(map_data::definition_refusal(scripted).find("script") != std::string::npos);
        auto listed = def;
        listed.flags |= 0x200;
        CHECK(!map_data::definition_refusal(listed).empty());
        auto flagged = def;
        flagged.flags |= 0x4000;
        CHECK(!map_data::definition_refusal(flagged).empty());
        auto swapped = def;
        swapped.swapped = true;
        CHECK(map_data::definition_refusal(swapped).find("swap") != std::string::npos);
        auto lights = def;
        lights.content_flags = 0x81;
        CHECK(!map_data::definition_refusal(lights).empty());

        // The game keeps the first initialisation: parent/content must match, extents may only shrink.
        Fixture reparented;
        reparented.parent = joaat("other_lod");
        CHECK(map_data::switch_refusal(def, map_data::read(build(reparented))).find("parent") != std::string::npos);
        auto parented = def;
        parented.parent = joaat("other_lod");
        CHECK(map_data::switch_refusal(parented, map_data::read(build(reparented))).empty());
        Fixture lod;
        lod.content = 3;
        CHECK(map_data::switch_refusal(def, map_data::read(build(lod))).find("content flags") != std::string::npos);
        Fixture wider;
        wider.streaming = {-30, -10, -10, 10, 10, 10};
        CHECK(map_data::switch_refusal(def, map_data::read(build(wider))).find("streaming extents") !=
              std::string::npos);
        Fixture moved;
        moved.entities = {-5, -5, -5, 7, 5, 5};
        CHECK(map_data::switch_refusal(def, map_data::read(build(moved))).find("entity extents") != std::string::npos);
        Fixture inside;
        inside.entities = {-1, -1, -1, 6.005f, 1, 1};
        CHECK(map_data::switch_refusal(def, map_data::read(build(inside))).empty());

        // Anything not self-describing CMapData META is refused (callers report restart-only).
        Fixture other_root;
        other_root.root_is_map = false;
        CHECK(throws([&] { map_data::read(build(other_root)); }));
        Fixture no_info;
        no_info.structure_info = false;
        CHECK(throws([&] { map_data::read(build(no_info)); }));
        auto broken = build({});
        broken[4] = 7;
        CHECK(throws([&] { map_data::read(broken); }));
        auto truncated = build({});
        truncated.resize(truncated.size() / 2);
        CHECK(throws([&] { map_data::read(truncated); }));
        CHECK(throws([] { map_data::read(Bytes(8)); }));
        interiors();
        types_and_manifests();
        std::cout << "map data tests passed (interiors, served flag, YTYP, manifest and collision readers)\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << "\n";
        return 1;
    }
}
