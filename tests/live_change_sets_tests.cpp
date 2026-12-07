// Live DLC map change-set classification and served bytes (no game): which change-set map packages are mounted in
// both Enabled states, every refusal reason (overlay conflicts with another pack, missing GROUP_MAP_SP, ...), that
// the generated pack is byte-identical whatever Enabled says, and, when it is installed, the real the_goat package.
#include "fixtures.hpp"
#include "meta_fixtures.hpp"
#include "sandloader/build_cache.hpp"
#include "sandloader/crypto.hpp"
#include "sandloader/live_change_sets.hpp"
#include "sandloader/live_interiors.hpp"
#include "sandloader/loose_dlc.hpp"
#include <cstdlib>
#include <functional>
#include <iostream>
#include <map>
#include <random>

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace fs = sandloader::fs;
using sandloader::Bytes;
namespace mf = meta_fixtures;
namespace {
Bytes text(std::string_view value) { return Bytes(value.begin(), value.end()); }
Bytes resource(std::uint32_t version, std::size_t body) {
    Bytes bytes(16 + body);
    for (auto [at, value] : {std::pair{0u, 0x37435352u}, {4u, version}, {8u, 0x00000123u}, {12u, 0x00000456u}})
        for (unsigned i = 0; i < 4; ++i) bytes[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
    for (std::size_t i = 16; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(i * 5);
    return bytes;
}
void keys(const fs::path& root) {
    fs::create_directories(root / "SandLoader.keys");
    for (auto name : {"aes.bin", "ng-decrypt.bin", "ng-encrypt.bin"})
        fs::copy_file(fs::current_path() / "crypto-fixtures/SandLoader.keys" / name, root / "SandLoader.keys" / name,
                      fs::copy_options::overwrite_existing);
}
// A PSO _manifest.ymf (the form the_goat ships): PSIN (16-byte header, then blocks), PMAP, PSCH, all big-endian, with
// the CPackFileMetaData layout of that file: hash block 1, imapDependencies_2 / itypDependencies_2 / Interiors records,
// root block last; empty MapDataGroups/HDTxdBindingArray/imapDependencies naming structures the schema omits.
Bytes pso_manifest(const mf::Manifest& m) {
    using sandloader::map_data::joaat;
    using sandloader::map_data::name_hash;
    auto be = [](Bytes& out, std::uint32_t v, unsigned size = 4) {
        for (int i = static_cast<int>(size) - 1; i >= 0; --i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    };
    Bytes hashes;
    auto list = [&](const std::vector<std::string>& names) {
        auto pointer = 1u | static_cast<std::uint32_t>(hashes.size() << 12);
        for (const auto& n : names) be(hashes, name_hash(n));
        return std::pair{names.empty() ? 0u : pointer, static_cast<std::uint32_t>(names.size())};
    };
    auto array = [&](Bytes& out, std::pair<std::uint32_t, std::uint32_t> a) {
        be(out, a.first);
        be(out, 0);
        be(out, a.second, 2);
        be(out, a.second, 2);
        be(out, 0);
    };
    Bytes imaps, ityps, interiors;
    for (const auto& [map, deps] : m.map_types) {
        be(imaps, name_hash(map));
        be(imaps, 0);
        array(imaps, list(deps));
    }
    for (const auto& [type, parents] : m.type_parents) {
        be(ityps, name_hash(type));
        be(ityps, 1);
        array(ityps, list(parents));
    }
    for (const auto& [name, bounds] : m.interiors) {
        be(interiors, name_hash(name));
        be(interiors, 0);
        array(interiors, list(bounds));
    }
    if (hashes.empty()) be(hashes, 0);
    Bytes root;
    for (int i = 0; i < 3; ++i) array(root, {0, 0});
    array(root, {m.map_types.empty() ? 0u : 2u, static_cast<std::uint32_t>(m.map_types.size())});
    array(root, {m.type_parents.empty() ? 0u : 3u, static_cast<std::uint32_t>(m.type_parents.size())});
    array(root, {m.interiors.empty() ? 0u : 4u, static_cast<std::uint32_t>(m.interiors.size())});
    const std::uint32_t imap_info = joaat("CImapDependencies"), ityp_info = joaat("CItypDependencies"),
                        bounds_info = joaat("CInteriorBoundsFiles"), root_info = joaat("CPackFileMetaData"),
                        flags_enum = joaat("manifestFlags");
    std::vector<std::pair<std::uint32_t, const Bytes*>> blocks{
        {6, &hashes}, {imap_info, &imaps}, {ityp_info, &ityps}, {bounds_info, &interiors}, {root_info, &root}};
    Bytes data(16, 0), map, schema;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> offsets;
    for (const auto& [name, bytes] : blocks) {
        offsets.emplace_back(static_cast<std::uint32_t>(data.size()), static_cast<std::uint32_t>(bytes->size()));
        data.insert(data.end(), bytes->begin(), bytes->end());
    }
    for (int i = 0; i < 4; ++i) data[i] = "PSIN"[i];
    for (int i = 0; i < 4; ++i) data[4 + i] = static_cast<std::uint8_t>(data.size() >> (24 - 8 * i));
    for (char c : std::string_view("PMAP")) map.push_back(static_cast<std::uint8_t>(c));
    be(map, static_cast<std::uint32_t>(16 + 16 * blocks.size()));
    be(map, 5);
    be(map, static_cast<std::uint32_t>(blocks.size()), 2);
    be(map, 0, 2);
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        be(map, blocks[i].first);
        be(map, offsets[i].first);
        be(map, 0);
        be(map, offsets[i].second);
    }
    struct Entry {
        std::uint32_t name;
        std::uint8_t type, sub;
        std::uint16_t offset;
        std::uint32_t ref;
    };
    auto record_entries = [&](std::uint32_t name) {
        return std::vector<Entry>{{name, 11, 7, 0, 0},
                                  {0x100, 14, 0, 0, flags_enum},
                                  {flags_enum, 15, 0, 4, 0x200001},
                                  {0x100, 11, 7, 0, 0},
                                  {joaat("itypDepArray"), 13, 0, 8, 3}};
    };
    std::vector<std::tuple<std::uint32_t, std::uint32_t, std::vector<Entry>>> infos{
        {imap_info, 24, record_entries(joaat("imapName"))},
        {ityp_info, 24, record_entries(joaat("itypName"))},
        {bounds_info, 24, {{joaat("Name"), 11, 7, 0, 0}, {0x100, 11, 7, 0, 0}, {joaat("Bounds"), 13, 0, 8, 1}}},
        {root_info,
         96,
         {{0x100, 12, 0, 0, joaat("CMapDataGroup")},
          {joaat("MapDataGroups"), 13, 0, 0, 0},
          {0x100, 12, 0, 0, joaat("CHDTxdAssetBinding")},
          {joaat("HDTxdBindingArray"), 13, 0, 16, 2},
          {0x100, 12, 0, 0, joaat("CImapDependency")},
          {joaat("imapDependencies"), 13, 0, 32, 4},
          {0x100, 12, 0, 0, imap_info},
          {joaat("imapDependencies_2"), 13, 0, 48, 6},
          {0x100, 12, 0, 0, ityp_info},
          {joaat("itypDependencies_2"), 13, 0, 64, 8},
          {0x100, 12, 0, 0, bounds_info},
          {joaat("Interiors"), 13, 0, 80, 10}}}};
    Bytes bodies;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> index;
    auto header = 12 + 8 * (infos.size() + 1);
    for (const auto& [name, length, entries] : infos) {
        index.emplace_back(name, static_cast<std::uint32_t>(header + bodies.size()));
        be(bodies, static_cast<std::uint32_t>(entries.size()));
        be(bodies, length);
        be(bodies, 0);
        for (const auto& e : entries) {
            be(bodies, e.name);
            bodies.push_back(e.type);
            bodies.push_back(e.sub);
            be(bodies, e.offset, 2);
            be(bodies, e.ref);
        }
    }
    index.emplace_back(flags_enum, static_cast<std::uint32_t>(header + bodies.size()));
    be(bodies, 0x01000001);
    be(bodies, 0);
    be(bodies, 0);  // one enum value
    for (char c : std::string_view("PSCH")) schema.push_back(static_cast<std::uint8_t>(c));
    be(schema, static_cast<std::uint32_t>(header + bodies.size()));
    be(schema, static_cast<std::uint32_t>(index.size()));
    for (const auto& [name, offset] : index) {
        be(schema, name);
        be(schema, offset);
    }
    schema.insert(schema.end(), bodies.begin(), bodies.end());
    Bytes out = data;
    out.insert(out.end(), map.begin(), map.end());
    out.insert(out.end(), schema.begin(), schema.end());
    return out;
}
void pso_manifests() {
    using sandloader::map_data::name_hash;
    mf::Manifest m;
    m.map_types = {{"goat_bar_milo", {"goat_int"}}, {"goat_bar_meta", {"goat_props"}}};
    m.type_parents = {{"goat_int", {"goat_props", "stock_parent"}}};
    m.interiors = {{"goat_bar", {"goat_bar"}}};
    auto manifest = sandloader::map_data::read_manifest(pso_manifest(m));
    CHECK(manifest.map_types.size() == 2 && manifest.map_types[0].first == name_hash("goat_bar_milo") &&
          manifest.map_types[0].second == std::vector<std::uint32_t>{name_hash("goat_int")});
    CHECK(manifest.map_types[1].second == std::vector<std::uint32_t>{name_hash("goat_props")});
    CHECK(manifest.type_parents.size() == 1 &&
          manifest.type_parents[0].second ==
              std::vector<std::uint32_t>({name_hash("goat_props"), name_hash("stock_parent")}));
    CHECK(manifest.interiors.size() == 1 && manifest.interiors[0].name == name_hash("goat_bar") &&
          manifest.interiors[0].bounds == std::vector<std::uint32_t>{name_hash("goat_bar")});
    CHECK(manifest.map_groups.empty() && manifest.hd_bindings == 0);
    auto broken = pso_manifest(m);
    broken.resize(broken.size() - 40);
    bool threw = false;
    try {
        sandloader::map_data::read_manifest(broken);
    } catch (const std::exception&) { threw = true; }
    CHECK(threw);
}
// A the_goat-shaped pack: an interior placement archive and an interior archive (enabled by <pack>_UPDATE_INTERIORS),
// an overlay archive replacing two stock Vespucci names (enabled by <pack>_UPDATE_WORLD), an empty GROUP_STARTUP set.
struct Pack {
    std::string pack = "mygoat", bound;
    std::map<std::string, Bytes> files;  // relative to the package root
    mf::Map milo, world;
    std::vector<mf::Archetype> archetypes;
    mf::Manifest manifest;
    bool pso = false;  // ship _manifest.ymf as PSO (like the_goat)
    std::string content, setup;
    std::string root() const { return "update/x64/dlcpacks/" + pack + "/dlc.rpf/"; }
    std::string placement() const { return root() + "x64/levels/gta5/interiors/int_placement_" + pack + ".rpf/"; }
    std::string interior() const { return root() + "x64/levels/gta5/interiors/int_" + pack + ".rpf/"; }
    std::string overlay() const { return root() + "x64/levels/gta5/exterior/update_content.rpf/"; }
    std::string item(std::string_view archive, bool overlay) const {
        return "    <Item>\n      <filename>dlc_" + pack + ":/%PLATFORM%/levels/gta5/" + std::string(archive) +
               "</filename>\n      <fileType>RPF_FILE</fileType>\n"
               "      <overlay value=\"" +
               (overlay ? "true" : "false") +
               "\" />\n      <disabled value=\"true\" />\n      <persistent value=\"true\" />\n"
               "      <loadCompletely value=\"true\" />\n      <contents>CONTENTS_DLC_MAP_DATA</contents>\n    "
               "</Item>\n";
    }
    std::string map_set(std::string_view name, std::vector<std::string> archives) const {
        std::string enable;
        for (const auto& a : archives)
            enable += "            <Item>dlc_" + pack + ":/%PLATFORM%/levels/gta5/" + a + "</Item>\n";
        return "    <Item>\n      <changeSetName>" + std::string(name) +
               "</changeSetName>\n      <mapChangeSetData>\n        <Item>\n"
               "          <associatedMap>MO_JIM_L11</associatedMap>\n          <filesToInvalidate />\n          "
               "<filesToDisable />\n"
               "          <filesToEnable>\n" +
               enable +
               "          </filesToEnable>\n          <txdToLoad />\n          <txdToUnload />\n"
               "          <residentResources />\n          <unregisterResources />\n        </Item>\n      "
               "</mapChangeSetData>\n"
               "      <requiresLoadingScreen value=\"true\" />\n      "
               "<loadingScreenContext>LOADINGSCREEN_CONTEXT_LAST_FRAME</loadingScreenContext>\n"
               "      <useCacheLoader value=\"true\" />\n    </Item>\n";
    }
    // stock: the overlay archive replaces the same two stock names as the_goat (another value: names of its own).
    explicit Pack(std::string name = "mygoat", bool stock = true)
        : pack(std::move(name)), bound(stock ? "vb_09_0" : pack + "_0") {
        milo.name = pack + "_bar_milo";
        milo.content = 9;
        milo.streaming = {-1200, -1300, 0, -1100, -1200, 60};
        milo.entities = {-1180, -1280, 5, -1120, -1220, 30};
        mf::Mlo mlo;
        mlo.archetype = sandloader::map_data::name_hash(pack + "_bar");
        milo.mlos = {mlo};
        world.name = stock ? "hei_vb_09_strm_0" : pack + "_strm_0";
        world.streaming = {-1400, -1500, -20, -1000, -1100, 120};
        world.entities = {-1300, -1400, 0, -1100, -1200, 80};
        archetypes = {{pack + "_prop"}, {pack + "_bar", true, {{0, 1}, {1, 0}}}};
        manifest.map_types = {{pack + "_bar_milo", {"int_" + pack}}};
        setup = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<SSetupData>\n  <deviceName>dlc_" + pack +
                "</deviceName>\n  <datFile>content.xml</datFile>\n"
                "  <timeStamp>01/01/1984 12:00:00</timeStamp>\n  <nameHash>" +
                pack +
                "</nameHash>\n  <contentChangeSets />\n  <contentChangeSetGroups>\n"
                "    <Item>\n      <NameHash>GROUP_STARTUP</NameHash>\n      <ContentChangeSets>\n        <Item>" +
                upper(pack) +
                "_UPDATE_AUTOGEN</Item>\n"
                "      </ContentChangeSets>\n    </Item>\n    <Item>\n      <NameHash>GROUP_MAP_SP</NameHash>\n      "
                "<ContentChangeSets>\n"
                "        <Item>" +
                upper(pack) + "_UPDATE_INTERIORS</Item>\n        <Item>" + upper(pack) +
                "_UPDATE_WORLD</Item>\n      </ContentChangeSets>\n"
                "    </Item>\n  </contentChangeSetGroups>\n  <startupScript />\n  <scriptCallstackSize value=\"0\" />\n"
                "  <type>EXTRACONTENT_COMPAT_PACK</type>\n  <order value=\"103\" />\n  <minorOrder value=\"0\" />\n  "
                "<isLevelPack value=\"false\" />\n"
                "  <dependencyPackHash />\n  <requiredVersion />\n  <subPackCount value=\"0\" />\n</SSetupData>\n";
        content = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<CDataFileMgr__ContentsOfDataFileXml>\n  <disabledFiles "
                  "/>\n  <includedXmlFiles />\n"
                  "  <dataFiles>\n" +
                  item("interiors/int_placement_" + pack + ".rpf", false) +
                  item("interiors/int_" + pack + ".rpf", false) + item("exterior/update_content.rpf", true) +
                  "  </dataFiles>\n  <contentChangeSets>\n"
                  "    <Item>\n      <changeSetName>" +
                  pack +
                  "_UPDATE_AUTOGEN</changeSetName>\n      <mapChangeSetData />\n      <filesToInvalidate />\n"
                  "      <filesToDisable />\n      <filesToEnable>\n      </filesToEnable>\n      <txdToLoad />\n      "
                  "<txdToUnload />\n"
                  "      <residentResources />\n      <unregisterResources />\n    </Item>\n" +
                  map_set(pack + "_UPDATE_INTERIORS",
                          {"interiors/int_placement_" + pack + ".rpf", "interiors/int_" + pack + ".rpf"}) +
                  map_set(upper(pack) + "_UPDATE_WORLD", {"exterior/update_content.rpf"}) +
                  "  </contentChangeSets>\n  <patchFiles />\n"
                  "</CDataFileMgr__ContentsOfDataFileXml>\n";
    }
    static std::string upper(std::string value) {
        for (auto& c : value) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return value;
    }
    void write(const fs::path& package) {
        write_file(package / "mod.json", text("{\"name\":\"My Goat\"}"));
        files[root() + "setup2.xml"] = text(setup);
        files[root() + "content.xml"] = text(content);
        files[placement() + pack + "_bar_milo.ymap"] = mf::ymap(milo);
        files[placement() + "_manifest.ymf"] = pso ? pso_manifest(manifest) : mf::manifest(manifest);
        files[interior() + "int_" + pack + ".ytyp"] = mf::ytyp("int_" + pack, archetypes);
        files.try_emplace(interior() + pack + "_bar.ybn", resource(43, 200));
        files.try_emplace(interior() + pack + "_bar_shell.ydr", resource(165, 300));
        files[overlay() + world.name + ".ymap"] = mf::ymap(world);
        files.try_emplace(overlay() + bound + ".ybn", resource(43, 100));
        for (const auto& [path, bytes] : files) write_file(package / fs::path(path), bytes);
    }
};
struct Game {
    fs::path root, mods;
    explicit Game(const fs::path& base) : root(base), mods(base / "SandLoader/mods") {
        keys(root);
        write_file(root / "update/update.rpf",
                   update_fixture("<Paths>\n</Paths>",
                                  "<Item><PoolName>InteriorProxy</PoolName><PoolSize value=\"300\"/></Item>"));
    }
    sandloader::Discovery discover() const { return sandloader::discover(mods); }
};
const sandloader::LiveChangeSetPackage& maps_of(const sandloader::Discovery& d, std::string_view id) {
    auto found = sandloader::live_change_sets::find(d, id);
    if (!found) throw std::runtime_error("change-set package missing: " + std::string(id));
    return *found;
}
const sandloader::ModPackage& package(const sandloader::Discovery& d, std::string_view id) {
    auto found = std::find_if(d.packages.begin(), d.packages.end(), [&](const auto& p) { return p.id == id; });
    if (found == d.packages.end()) throw std::runtime_error("package missing");
    return *found;
}
fs::path base;
unsigned cases = 0;
std::string refusal(const std::function<void(Pack&)>& tweak, const std::function<void(const Game&)>& extra = {}) {
    Game game(base / ("case" + std::to_string(++cases)));
    Pack pack;
    tweak(pack);
    pack.write(game.mods / "Goat");
    if (extra) extra(game);
    auto d = game.discover();
    const auto& result = maps_of(d, "Goat");
    CHECK(package(d, "Goat").live_change_set == result.refusal.empty());
    return result.refusal;
}
bool has(const std::string& text, std::string_view needle) { return text.find(needle) != std::string::npos; }
void replace(std::string& text, std::string_view from, std::string_view to) {
    auto at = text.find(from);
    if (at == std::string::npos) throw std::runtime_error("fixture text missing: " + std::string(from));
    text.replace(at, from.size(), to);
}

void qualifying_and_mounting() {
    using sandloader::map_data::name_hash;
    Game game(base / "mount");
    Pack on("mygoat"), off("othergoat", false);
    on.write(game.mods / "Goat");
    off.write(game.mods / "Hidden");
    write_file(game.mods / "Plain/mod.json", text("{}"));
    write_file(game.mods / "Plain/x64i.rpf/levels/gta5/area.rpf/area.ymap", mf::ymap({}));
    write_file(game.root / "SandLoader.ini", text("[Mod:Hidden]\nEnabled=0\n"));
    auto d = game.discover();
    CHECK(d.live_change_sets.size() == 2);
    const auto& a = maps_of(d, "Goat");
    if (!a.refusal.empty()) std::cerr << "unexpected refusal: " << a.refusal << '\n';
    CHECK(a.refusal.empty() && a.pack == "mygoat" && a.archive == "update/x64/dlcpacks/mygoat/dlc.rpf" &&
          a.name_hash == name_hash("mygoat"));
    CHECK(a.sets.size() == 2 && a.sets[0].name == "MYGOAT_UPDATE_INTERIORS" &&
          a.sets[0].hash == name_hash("mygoat_update_interiors"));
    CHECK(a.sets[1].name == "MYGOAT_UPDATE_WORLD" && a.sets[0].loading_screen &&
          a.sets[1].archives == std::vector<std::string>{"x64/levels/gta5/exterior/update_content.rpf"});
    CHECK(a.sets[0].archives.size() == 2);
    CHECK(a.overlay_archives == std::vector<std::string>{"x64/levels/gta5/exterior/update_content.rpf"});
    CHECK(a.maps.size() == 2 && a.proxies() == 1);
    auto milo = std::find_if(a.maps.begin(), a.maps.end(), [](const auto& m) { return m.name == "mygoat_bar_milo"; });
    auto world = std::find_if(a.maps.begin(), a.maps.end(), [](const auto& m) { return m.name == "hei_vb_09_strm_0"; });
    CHECK(milo != a.maps.end() && milo->interior && !milo->overlay && milo->archetype == name_hash("mygoat_bar"));
    CHECK(world != a.maps.end() && world->overlay && !world->interior && world->area[0] == -1400 &&
          world->area[5] == 120);
    CHECK(a.files.size() == 6 && std::count(a.files.begin(), a.files.end(), "vb_09_0.ybn") == 1);
    CHECK(maps_of(d, "Hidden").refusal.empty() && sandloader::live_change_sets::reserved_proxies(d) == 2);
    // Behaviour change: the disabled change-set package stays mounted (its pack is built and registered, inactive).
    CHECK(package(d, "Goat").live_change_set && package(d, "Hidden").live_change_set && !package(d, "Hidden").enabled);
    CHECK(d.loose_dlc.size() == 2 && d.dlc_packs == std::vector<std::string>({"mygoat", "othergoat"}));
    for (const auto& pack : d.loose_dlc) {
        CHECK(pack.skipped.empty() && pack.live_interior.empty());
        CHECK(pack.live_change_set == (pack.pack == "mygoat" ? "Goat" : "Hidden") &&
              pack.inactive == (pack.pack == "othergoat"));
    }
    // A change-set pack is not a live-interior pack (map change sets refuse there), plain packages are neither.
    CHECK(sandloader::live_interiors::find(d, "Goat") && !sandloader::live_interiors::find(d, "Goat")->refusal.empty());
    CHECK(!sandloader::live_change_sets::find(d, "Plain"));
    write_file(game.root / "SandLoader.ini", text("[Mod:Hidden]\nEnabled=0\n[Mod:Plain]\nEnabled=0\n"));
    d = game.discover();
    CHECK(std::none_of(d.overrides.begin(), d.overrides.end(), [](const auto& o) { return o.mod_id == "Plain"; }));
    CHECK(d.loose_dlc.size() == 2);
    // A pack without map change sets is no candidate at all (it keeps the ordinary unpacked-DLC rules).
    {
        Game other(base / "nomaps");
        Pack plain("plainpack");
        plain.content = plain.content.substr(0, plain.content.find("  <contentChangeSets>")) +
                        "  <contentChangeSets />\n  <patchFiles />\n</CDataFileMgr__ContentsOfDataFileXml>\n";
        plain.write(other.mods / "Plain");
        auto none = other.discover();
        CHECK(none.live_change_sets.empty() && !package(none, "Plain").live_change_set);
    }
}
void refusals() {
    CHECK(refusal([](Pack&) {}).empty());
    // setup2.xml groups.
    CHECK(has(refusal([](Pack& p) {
                  replace(p.setup, "<NameHash>GROUP_MAP_SP</NameHash>", "<NameHash>GROUP_UNUSED</NameHash>");
              }),
              "GROUP_UNUSED"));
    CHECK(has(refusal([](Pack& p) {
                  auto from = p.setup.find("    <Item>\n      <NameHash>GROUP_MAP_SP");
                  auto to = p.setup.find("  </contentChangeSetGroups>");
                  p.setup.erase(from, to - from);
              }),
              "no GROUP_MAP_SP"));
    CHECK(has(refusal([](Pack& p) {
                  replace(p.setup, "<NameHash>GROUP_STARTUP</NameHash>", "<NameHash>GROUP_MAP</NameHash>");
              }),
              "GROUP_MAP (multiplayer)"));
    CHECK(has(
        refusal([](Pack& p) { replace(p.setup, "<startupScript />", "<startupScript>goat_start</startupScript>"); }),
        "starts a script"));
    CHECK(has(
        refusal([](Pack& p) { replace(p.setup, "<isLevelPack value=\"false\" />", "<isLevelPack value=\"true\" />"); }),
        "level pack"));
    CHECK(has(refusal([](Pack& p) { replace(p.setup, "<nameHash>mygoat</nameHash>", "<nameHash></nameHash>"); }),
              "no nameHash"));
    CHECK(has(refusal([](Pack& p) {
                  replace(p.setup, "<Item>MYGOAT_UPDATE_WORLD</Item>",
                          "<Item>MYGOAT_UPDATE_WORLD</Item><Item>MISSING_SET</Item>");
              }),
              "MISSING_SET is not defined"));
    // content.xml.
    CHECK(
        has(refusal([](Pack& p) { replace(p.content, "<disabled value=\"true\" />", "<disabled value=\"false\" />"); }),
            "enabled (outside the change sets)"));
    CHECK(has(refusal([](Pack& p) {
                  replace(p.content, "<fileType>RPF_FILE</fileType>", "<fileType>DLC_ITYP_REQUEST</fileType>");
              }),
              "DLC_ITYP_REQUEST"));
    CHECK(has(refusal([](Pack& p) {
                  replace(p.content, "          <filesToDisable />",
                          "          <filesToDisable><Item>x</Item></filesToDisable>");
              }),
              "filesToDisable"));
    CHECK(has(refusal([](Pack& p) {
                  replace(p.content, "      <txdToLoad />", "      <txdToLoad><Item>x</Item></txdToLoad>");
              }),
              "txdToLoad"));
    CHECK(has(refusal([](Pack& p) {
                  replace(p.content, "      <useCacheLoader value=\"true\" />",
                          "      <executionConditions><Item>$level=gta5</Item></executionConditions>");
              }),
              "executionConditions"));
    CHECK(has(
        refusal([](Pack& p) {
            replace(p.content, "      <filesToEnable>\n      </filesToEnable>",
                    "      <filesToEnable>\n        "
                    "<Item>dlc_mygoat:/%PLATFORM%/levels/gta5/interiors/int_mygoat.rpf</Item>\n      </filesToEnable>");
        }),
        "AUTOGEN uses <filesToEnable>"));
    CHECK(has(refusal([](Pack& p) {
                  replace(p.content, "<changeSetName>mygoat_UPDATE_AUTOGEN</changeSetName>\n      <mapChangeSetData />",
                          "<changeSetName>mygoat_UPDATE_AUTOGEN</changeSetName>\n      "
                          "<mapChangeSetData><Item><associatedMap>x</associatedMap></Item></mapChangeSetData>");
              }),
              "GROUP_STARTUP change set"));
    CHECK(has(refusal([](Pack& p) {
                  replace(p.content, "<Item>dlc_mygoat:/%PLATFORM%/levels/gta5/exterior/update_content.rpf</Item>", "");
              }),
              "enables no map archive"));
    CHECK(has(refusal([](Pack& p) {
                  replace(p.content, "<Item>dlc_mygoat:/%PLATFORM%/levels/gta5/interiors/int_mygoat.rpf</Item>", "");
              }),
              "never enabled"));
    CHECK(has(refusal([](Pack& p) {
                  replace(p.content, "dlc_mygoat:/%PLATFORM%/levels/gta5/exterior", "platform:/levels/gta5/exterior");
              }),
              "outside the pack"));
    // An unreadable content.xml is no change-set candidate (the row keeps "Restart required: unpacked DLC pack").
    {
        Game game(base / ("case" + std::to_string(++cases)));
        Pack broken;
        broken.content = "<broken>";
        broken.write(game.mods / "Goat");
        auto d = game.discover();
        CHECK(!sandloader::live_change_sets::find(d, "Goat") && !package(d, "Goat").live_change_set);
    }
    CHECK(has(
        refusal([](Pack& p) { p.files[p.root() + "x64/levels/gta5/interiors/extra.rpf/x.ytd"] = resource(13, 10); }),
        "not registered by content.xml"));
    // Files, manifests, maps.
    CHECK(has(refusal([](Pack& p) { p.files[p.root() + "common/data/handling.meta"] = text("<x/>"); }),
              "not inside a map archive"));
    CHECK(has(refusal([](Pack& p) { p.files[p.interior() + "goat.ymt"] = text("x"); }), "not map content"));
    CHECK(has(refusal([](Pack& p) { p.manifest.map_types.push_back({"hei_vb_09_strm_0", {"int_mygoat"}}); }),
              "does not own"));
    CHECK(refusal([](Pack& p) {
              p.manifest.map_types[0].second.push_back("stock_types");
          }).empty());  // own map needs a stock YTYP
    CHECK(refusal([](Pack& p) { p.manifest.type_parents = {{"int_mygoat", {"stock_parent"}}}; }).empty());
    CHECK(has(refusal([](Pack& p) { p.manifest.type_parents = {{"stock_types", {"int_mygoat"}}}; }), "type file"));
    CHECK(has(refusal([](Pack& p) { p.manifest.groups = {{"mygoat_bar_milo", {"stock_collision"}}}; }),
              "groups collision"));
    CHECK(has(refusal([](Pack& p) { p.manifest.interiors = {{"stock_interior", {}}}; }), "does not define"));
    CHECK(has(refusal([](Pack& p) { p.manifest.hd_bindings = 1; }), "HD textures"));
    CHECK(refusal([](Pack& p) {
              p.pso = true;
              p.manifest.type_parents = {{"int_mygoat", {"stock_parent"}}};
          }).empty());
    CHECK(has(refusal([](Pack& p) {
                  p.pso = true;
                  p.manifest.map_types.push_back({"stock_map", {"int_mygoat"}});
              }),
              "does not own"));
    CHECK(has(refusal([](Pack& p) { p.files[p.overlay() + "_manifest.ymf"] = mf::manifest({}); }),
              "overlay archive would change stock maps"));
    CHECK(has(refusal([](Pack& p) { p.milo.mlos.push_back(p.milo.mlos[0]); }), "2 interiors"));
    CHECK(has(refusal([](Pack& p) {
                  p.world.streaming = {0, 0, 0, 0, 0, 0};
                  p.world.entities = {0, 0, 0, 0, 0, 0};
              }),
              "no extents"));
    // Other mods: files outside the pack, contributions to the pack, the same overlay name (another pack overlays the
    // same stock file) in any state, the same name as a loose file, the same pack name, LooseDlc=0.
    CHECK(has(refusal([](Pack&) {},
                      [](const Game& g) {
                          write_file(g.mods / "Goat/x64i.rpf/levels/gta5/area.rpf/area.ymap", mf::ymap({}));
                      }),
              "outside"));
    CHECK(has(
        refusal(
            [](Pack&) {},
            [](const Game& g) {
                write_file(g.mods / "Other/mod.json", text("{}"));
                write_file(
                    g.mods /
                        "Other/update/x64/dlcpacks/mygoat/dlc.rpf/x64/levels/gta5/interiors/int_mygoat.rpf/extra.ytd",
                    resource(13, 10));
            }),
        "same DLC pack"));
    CHECK(has(refusal([](Pack&) {},
                      [](const Game& g) {
                          Pack other("rivalgoat");
                          other.write(g.mods / "Rival");
                          write_file(g.root / "SandLoader.ini", text("[Mod:Rival]\nEnabled=0\n"));  // any state
                      }),
              "both would overlay the same stock file"));
    CHECK(has(refusal([](Pack&) {},
                      [](const Game& g) {
                          write_file(g.mods / "Other/mod.json", text("{}"));
                          write_file(g.mods / "Other/x64i.rpf/levels/gta5/area.rpf/mygoat_bar_shell.ydr",
                                     resource(165, 10));
                      }),
              "same name as a file of Other"));
    CHECK(has(refusal([](Pack&) {},
                      [](const Game& g) {
                          write_file(g.mods / "x64i.rpf/levels/gta5/area.rpf/mygoat_bar_milo.ymap", mf::ymap({}));
                      }),
              "loose files"));
    CHECK(has(refusal([](Pack&) {},
                      [](const Game& g) { write_file(g.root / "SandLoader.ini", text("[Loader]\nLooseDlc=0\n")); }),
              "LooseDlc=0"));
}
std::string xml_of(const fs::path& root, const sandloader::BuildResult& result, std::string_view inner) {
    auto stock = sandloader::read_loose(root / "update/update.rpf");
    auto update = std::find_if(result.patches.begin(), result.patches.end(),
                               [](const auto& p) { return p.path == "update/update.rpf"; });
    CHECK(update != result.patches.end());
    write_file(root / "observed-update.rpf", materialize(stock, *update));
    sandloader::ArchiveFile file(root / "observed-update.rpf");
    auto toc = sandloader::read_toc(file, 0);
    auto bytes = sandloader::read_binary(file, toc, *toc.find(inner));
    return {bytes.begin(), bytes.end()};
}
void served_bytes() {
    Game game(base / "served");
    Pack pack;
    pack.write(game.mods / "Goat");
    const auto archive = pack.root().substr(0, pack.root().size() - 1);
    auto build = [&](bool enabled, bool armed, const std::string& folder) {
        write_file(game.root / "SandLoader.ini", text(enabled ? "" : "[Mod:Goat]\nEnabled=0\n"));
        auto d = game.discover();
        CHECK(package(d, "Goat").enabled == enabled && package(d, "Goat").live_change_set);
        sandloader::BuildCacheOptions options;
        options.enabled = false;
        options.live_change_sets = armed;
        options.loose_dlc_directory = game.root / folder;
        return std::pair{d, sandloader::build_patches(game.root, d, game.root / "module", false, {}, {}, &options)};
    };
    auto [on_d, on] = build(true, true, "on");
    auto [off_d, off] = build(false, true, "off");
    CHECK(on.diagnostics.empty() && off.diagnostics.empty());
    // Identical bytes and name in both Enabled states: the mounted pack never changes when the mod is toggled.
    CHECK(on.loose_dlc.at(archive).lexically_relative(game.root / "on") ==
          off.loose_dlc.at(archive).lexically_relative(game.root / "off"));
    CHECK(sandloader::read_loose(on.loose_dlc.at(archive)) == sandloader::read_loose(off.loose_dlc.at(archive)));
    CHECK(xml_of(game.root, on, "common/data/dlclist.xml").find("dlcpacks:/mygoat/") != std::string::npos);
    CHECK(xml_of(game.root, off, "common/data/dlclist.xml").find("dlcpacks:/mygoat/") != std::string::npos);
    // gameconfig.xml reserves the pack's interior proxy (300 + 1) for its first switch on.
    CHECK(xml_of(game.root, off, "common/data/gameconfig.xml").find("<PoolSize value=\"301\"/>") != std::string::npos);
    // Unarmed hooks: today's rules. Disabled is not mounted, enabled is served as before, no reservation.
    auto [plain_d, plain] = build(true, false, "plain");
    CHECK(sandloader::read_loose(plain.loose_dlc.at(archive)) == sandloader::read_loose(on.loose_dlc.at(archive)));
    CHECK(xml_of(game.root, plain, "common/data/gameconfig.xml").find("<PoolSize value=\"300\"/>") !=
          std::string::npos);
    auto [hidden_d, hidden] = build(false, false, "hidden");
    CHECK(hidden.loose_dlc.empty() && hidden.loose_dlc_failures.empty());
}
// The real the_goat package, when installed (read only: its small files are copied, the rest become placeholders).
void real_the_goat() {
    fs::path source;
    if (auto env = std::getenv("SANDLOADER_THE_GOAT"))
        source = env;
    else
        source = "C:/Program Files (x86)/Steam/steamapps/common/Grand Theft Auto V Enhanced/SandLoader/mods/the_goat";
    std::error_code ec;
    if (!fs::is_directory(source, ec)) {
        std::cout << "the_goat not installed; real-package check skipped\n";
        return;
    }
    Game game(base / "the_goat");
    auto target = game.mods / "the_goat";
    for (fs::recursive_directory_iterator it(source, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        auto relative = it->path().lexically_relative(source);
        auto extension = sandloader::lower_ascii(it->path().extension().string());
        if (extension == ".xml" || extension == ".ymap" || extension == ".ytyp" || extension == ".ymf" ||
            extension == ".json")
            write_file(target / relative, sandloader::read_loose(it->path()));
        else
            write_file(target / relative, resource(13, 16));
    }
    auto d = game.discover();
    const auto& goat = maps_of(d, "the_goat");
    std::cout << "the_goat: live=" << goat.refusal.empty() << " reason=" << goat.refusal << " sets=" << goat.sets.size()
              << " maps=" << goat.maps.size() << " proxies=" << goat.proxies() << "\n";
    CHECK(goat.refusal.empty());
    CHECK(goat.name_hash == 0x8002c40e && goat.sets.size() == 2 && goat.sets[0].hash == 0x4bba0835 &&
          goat.sets[1].hash == 0x34908277);
    CHECK(goat.overlay_archives.size() == 1 && goat.proxies() == 1);
}
}  // namespace
int main() {
    try {
        base = fs::temp_directory_path() / ("sandloader-live-change-sets-" + std::to_string(std::random_device{}()));
        pso_manifests();
        qualifying_and_mounting();
        refusals();
        served_bytes();
        real_the_goat();
        std::error_code ignored;
        fs::remove_all(base, ignored);
        std::cout << "Live DLC map change-set classification (" << cases
                  << " cases), served-bytes invariance and proxy reservation passed\n";
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
}
