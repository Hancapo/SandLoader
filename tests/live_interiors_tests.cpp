// Live interior classification and served bytes (no game): which new-interior packages are mounted in both
// Enabled states, every refusal reason, and that the generated pack is byte-identical whatever Enabled says.
#include "fixtures.hpp"
#include "meta_fixtures.hpp"
#include "sandloader/build_cache.hpp"
#include "sandloader/crypto.hpp"
#include "sandloader/live_interiors.hpp"
#include "sandloader/loose_dlc.hpp"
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
    for (std::size_t i = 16; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(i * 3);
    return bytes;
}
void keys(const fs::path& root) {
    fs::create_directories(root / "SandLoader.keys");
    for (auto name : {"aes.bin", "ng-decrypt.bin", "ng-encrypt.bin"})
        fs::copy_file(fs::current_path() / "crypto-fixtures/SandLoader.keys" / name, root / "SandLoader.keys" / name,
                      fs::copy_options::overwrite_existing);
}
// A qualifying interior pack: one MLO map, a child prop map, its YTYP, the interior collision (named like the MLO
// archetype), a shell collision grouped with the MLO map in _manifest.ymf, a texture, content.xml and setup2.xml.
struct Pack {
    std::string pack = "myint";
    std::map<std::string, Bytes> files;  // relative to the package root
    mf::Map interior, props;
    std::vector<mf::Archetype> archetypes;
    mf::Manifest manifest;
    std::string content, setup;
    std::string root() const { return "update/x64/dlcpacks/" + pack + "/dlc.rpf/"; }
    std::string archive() const { return root() + "x64/levels/gta5/interiors/" + pack + ".rpf/"; }
    explicit Pack(std::string name = "myint") : pack(std::move(name)) {
        interior.name = pack + "_int";
        interior.content = 9;
        mf::Mlo mlo;
        mlo.archetype = sandloader::map_data::name_hash("int_" + pack);
        interior.mlos = {mlo};
        props.name = pack + "_props";
        props.parent = sandloader::map_data::name_hash(pack + "_int");
        archetypes = {{pack + "_chair"}, {"int_" + pack, true, {{0, 1}, {1, 0}}}};
        manifest.map_types = {{pack + "_int", {pack}}, {pack + "_props", {pack}}};
        manifest.groups = {{pack + "_int", {pack + "_shell"}}};
        setup = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<SSetupData>\n  <deviceName>dlc_" + pack +
                "</deviceName>\n  <datFile>content.xml</datFile>\n"
                "  <timeStamp>01/01/2026 00:00:00</timeStamp>\n  <nameHash>" +
                pack +
                "</nameHash>\n  <contentChangeSetGroups>\n    <Item>\n"
                "      <NameHash>GROUP_STARTUP</NameHash>\n      <ContentChangeSets><Item>" +
                pack +
                "_AUTOGEN</Item></ContentChangeSets>\n    </Item>\n"
                "  </contentChangeSetGroups>\n  <startupScript />\n  "
                "<type>EXTRACONTENT_COMPAT_PACK</type>\n</SSetupData>\n";
        content =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<CDataFileMgr__ContentsOfDataFileXml>\n  <disabledFiles />\n  "
            "<includedXmlFiles />\n"
            "  <includedDataFiles />\n  <dataFiles>\n    <Item>\n      <filename>dlc_" +
            pack + ":/%PLATFORM%/levels/gta5/interiors/" + pack +
            ".rpf</filename>\n"
            "      <fileType>RPF_FILE</fileType>\n      <overlay value=\"false\" />\n      <disabled value=\"true\" "
            "/>\n      <persistent value=\"true\" />\n"
            "    </Item>\n  </dataFiles>\n  <contentChangeSets>\n    <Item>\n      <changeSetName>" +
            pack +
            "_AUTOGEN</changeSetName>\n"
            "      <mapChangeSetData />\n      <filesToInvalidate />\n      <filesToDisable />\n      <filesToEnable>\n"
            "        <Item>dlc_" +
            pack + ":/%PLATFORM%/levels/gta5/interiors/" + pack +
            ".rpf</Item>\n      </filesToEnable>\n    </Item>\n"
            "  </contentChangeSets>\n  <patchFiles />\n</CDataFileMgr__ContentsOfDataFileXml>\n";
    }
    void write(const fs::path& package) {
        write_file(package / "mod.json", text("{}"));
        files[root() + "setup2.xml"] = text(setup);
        files[root() + "content.xml"] = text(content);
        files[archive() + pack + "_int.ymap"] = mf::ymap(interior);
        files[archive() + pack + "_props.ymap"] = mf::ymap(props);
        files[archive() + pack + ".ytyp"] = mf::ytyp(pack, archetypes);
        files[archive() + "_manifest.ymf"] = mf::manifest(manifest);
        files.try_emplace(archive() + "int_" + pack + ".ybn", resource(43, 200));
        files.try_emplace(archive() + pack + "_shell.ybn", resource(43, 100));
        files.try_emplace(archive() + pack + "_tex.ytd", resource(13, 300));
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
const sandloader::LiveInteriorPackage& interior(const sandloader::Discovery& d, std::string_view id) {
    auto found = sandloader::live_interiors::find(d, id);
    if (!found) throw std::runtime_error("interior package missing: " + std::string(id));
    return *found;
}
const sandloader::ModPackage& package(const sandloader::Discovery& d, std::string_view id) {
    auto found = std::find_if(d.packages.begin(), d.packages.end(), [&](const auto& p) { return p.id == id; });
    if (found == d.packages.end()) throw std::runtime_error("package missing");
    return *found;
}
fs::path base;
unsigned cases = 0;
// One package, tweaked; returns its classification refusal (empty: qualifies).
std::string refusal(const std::function<void(Pack&)>& tweak, const std::function<void(const Game&)>& extra = {}) {
    Game game(base / ("case" + std::to_string(++cases)));
    Pack pack;
    tweak(pack);
    pack.write(game.mods / "Interior");
    if (extra) extra(game);
    auto d = game.discover();
    const auto& result = interior(d, "Interior");
    CHECK(package(d, "Interior").live_interior == result.refusal.empty());
    return result.refusal;
}
bool has(const std::string& text, std::string_view needle) { return text.find(needle) != std::string::npos; }

void qualifying_and_mounting() {
    Game game(base / "mount");
    Pack on("myint"), off("otherint");
    on.write(game.mods / "Interior");
    off.write(game.mods / "Hidden");
    write_file(game.mods / "Plain/mod.json", text("{}"));
    write_file(game.mods / "Plain/x64i.rpf/levels/gta5/area.rpf/area.ymap", mf::ymap({}));
    write_file(game.root / "SandLoader.ini", text("[Mod:Hidden]\nEnabled=0\n"));
    auto d = game.discover();
    CHECK(d.live_interiors.size() == 2);
    const auto& a = interior(d, "Interior");
    CHECK(a.refusal.empty() && a.pack == "myint" && a.archive == "update/x64/dlcpacks/myint/dlc.rpf");
    CHECK(a.maps.size() == 2 && a.maps[0].name == "myint_int" && a.maps[0].interior && a.maps[0].depth == 0);
    CHECK(a.maps[1].name == "myint_props" && !a.maps[1].interior && a.maps[1].depth == 1 &&
          a.maps[1].parent == a.maps[0].hash);
    CHECK(a.maps[0].archetype == sandloader::map_data::name_hash("int_myint") && a.proxies() == 1);
    CHECK(std::count(a.files.begin(), a.files.end(), "myint_int.ymap") == 1 &&
          std::count(a.files.begin(), a.files.end(), "myint.ytyp") == 1);
    CHECK(a.files.size() == 6 && a.archetypes.size() == 2 && a.file_archives.size() == 6);
    CHECK(a.file_archives[0] == "x64/levels/gta5/interiors/myint.rpf");
    CHECK(interior(d, "Hidden").refusal.empty() && sandloader::live_interiors::reserved_proxies(d) == 2);
    // Behaviour change: the disabled live-interior package stays mounted (its pack is built and registered).
    CHECK(package(d, "Interior").live_interior && package(d, "Hidden").live_interior && !package(d, "Hidden").enabled);
    CHECK(d.loose_dlc.size() == 2 && d.dlc_packs == std::vector<std::string>({"myint", "otherint"}));
    for (const auto& pack : d.loose_dlc) {
        CHECK(pack.skipped.empty());
        CHECK(pack.live_interior == (pack.pack == "myint" ? "Interior" : "Hidden") &&
              pack.inactive == (pack.pack == "otherint"));
    }
    CHECK(!sandloader::live_interiors::find(d, "Plain"));
    // A non-interior package keeps today's semantics: disabled means not loaded.
    write_file(game.root / "SandLoader.ini", text("[Mod:Hidden]\nEnabled=0\n[Mod:Plain]\nEnabled=0\n"));
    d = game.discover();
    CHECK(std::none_of(d.overrides.begin(), d.overrides.end(), [](const auto& o) { return o.mod_id == "Plain"; }));
    CHECK(d.loose_dlc.size() == 2);
}
void refusals() {
    using sandloader::map_data::name_hash;
    CHECK(refusal([](Pack&) {}).empty());
    CHECK(has(refusal([](Pack& p) { p.props.parent = name_hash("stock_lod"); }), "parent map"));
    CHECK(has(refusal([](Pack& p) { p.interior.content |= 0x80; }), "LOD or distant lights"));
    CHECK(has(refusal([](Pack& p) { p.props.lights = 3; }), "LODLightsSOA"));
    CHECK(has(refusal([](Pack& p) { p.props.occluders = 1; }), "boxOccluders"));
    CHECK(has(refusal([](Pack& p) { p.files[p.archive() + "walls.ybn"] = resource(43, 10); }),
              "walls.ybn is not grouped"));
    CHECK(has(refusal([](Pack& p) { p.manifest.groups.clear(); }), "myint_shell.ybn is not grouped"));
    // The interior's own collision (named like the MLO archetype) and _manifest Interiors bounds need no group.
    CHECK(refusal([](Pack& p) {
              p.manifest.interiors = {{"int_myint", {"hi@int_myint"}}};
              p.files[p.archive() + "hi@int_myint.ybn"] = resource(43, 10);
          }).empty());
    CHECK(has(refusal([](Pack& p) { p.interior.mlos.push_back(p.interior.mlos[0]); }), "2 interiors"));
    CHECK(has(refusal([](Pack& p) { p.interior.flags = 1; }), "already script-managed"));
    CHECK(has(refusal([](Pack& p) { p.interior.flags = 2; }), "map flags"));
    CHECK(has(refusal([](Pack& p) { p.manifest.map_types = {{"myint_props", {"myint"}}}; }),
              "no _manifest.ymf type dependency"));
    CHECK(has(refusal([](Pack& p) { p.manifest.map_types.push_back({"stock_map", {"myint"}}); }), "does not own"));
    CHECK(has(refusal([](Pack& p) { p.manifest.map_types[0].second.push_back("stock_types"); }), "does not own"));
    CHECK(has(refusal([](Pack& p) { p.manifest.groups.push_back({"stock_group", {}}); }), "not a map of the package"));
    CHECK(has(refusal([](Pack& p) { p.manifest.type_parents = {{"myint", {"stock_parent"}}}; }), "does not own"));
    CHECK(has(refusal([](Pack& p) { p.manifest.interiors = {{"int_stock", {}}}; }), "does not define"));
    CHECK(has(refusal([](Pack& p) { p.manifest.hd_bindings = 1; }), "HD textures"));
    CHECK(has(refusal([](Pack& p) {
                  p.archetypes[1].mlo = false;
                  p.manifest.groups[0].second.push_back("int_myint");
              }),
              "YTYPs do not define"));
    // Permanent YTYPs and every other content.xml data type stay restart-only.
    CHECK(has(refusal([](Pack& p) {
                  auto at = p.content.find("  </dataFiles>");
                  p.content.insert(at, "    "
                                       "<Item><filename>dlc_myint:/%PLATFORM%/levels/gta5/interiors/myint.rpf/"
                                       "myint.ytyp</filename><fileType>DLC_ITYP_REQUEST</fileType></Item>\n");
              }),
              "DLC_ITYP_REQUEST"));
    CHECK(has(refusal([](Pack& p) {
                  p.content.replace(p.content.find("<overlay value=\"false\""), 23, "<overlay value=\"true\"");
              }),
              "overlays"));
    CHECK(has(refusal([](Pack& p) {
                  p.content.replace(p.content.find("<filesToDisable />"), 18,
                                    "<filesToDisable><Item>x</Item></filesToDisable>");
              }),
              "filesToDisable"));
    CHECK(has(refusal([](Pack& p) { p.content.replace(p.content.find("dlc_myint:/%PLATFORM%"), 21, "platform:"); }),
              "outside the pack"));
    CHECK(has(refusal([](Pack& p) { p.content = "<broken>"; }), "content.xml cannot be read"));
    CHECK(has(refusal([](Pack& p) {
                  p.setup.replace(p.setup.find("<startupScript />"), 17, "<startupScript>myint_start</startupScript>");
              }),
              "starts a script"));
    CHECK(has(refusal([](Pack& p) { p.files[p.root() + "common/data/handling.meta"] = text("<x/>"); }),
              "not inside a map archive"));
    CHECK(has(refusal([](Pack& p) { p.files[p.archive() + "myint.ymt"] = text("x"); }), "not interior map content"));
    CHECK(has(
        refusal([](Pack& p) { p.files[p.root() + "x64/levels/gta5/interiors/other.rpf/x.ytd"] = resource(13, 10); }),
        "not registered by content.xml"));
    // Files outside the pack, other mods adding to the pack, name and archetype clashes, gameconfig replacements.
    CHECK(has(refusal([](Pack&) {},
                      [](const Game& g) {
                          write_file(g.mods / "Interior/x64i.rpf/levels/gta5/area.rpf/area.ymap", mf::ymap({}));
                      }),
              "outside"));
    CHECK(
        has(refusal([](Pack&) {},
                    [](const Game& g) {
                        write_file(g.mods / "Other/mod.json", text("{}"));
                        write_file(
                            g.mods /
                                "Other/update/x64/dlcpacks/myint/dlc.rpf/x64/levels/gta5/interiors/myint.rpf/extra.ytd",
                            resource(13, 10));
                    }),
            "same DLC pack"));
    CHECK(has(refusal([](Pack&) {},
                      [](const Game& g) {
                          write_file(g.mods / "Other/mod.json", text("{}"));
                          write_file(g.mods / "Other/x64i.rpf/levels/gta5/area.rpf/myint_tex.ytd", resource(13, 10));
                          write_file(g.root / "SandLoader.ini", text("[Mod:Other]\nEnabled=0\n"));  // any state
                      }),
              "same name as a file of Other"));
    CHECK(has(refusal([](Pack&) {},
                      [](const Game& g) {
                          write_file(g.mods / "x64i.rpf/levels/gta5/area.rpf/myint_int.ymap", mf::ymap({}));
                      }),
              "loose files"));
    CHECK(has(refusal([](Pack&) {},
                      [](const Game& g) {
                          Pack other("twin");
                          other.archetypes[0].name = "myint_chair";
                          other.write(g.mods / "Twin");
                      }),
              "also defined by Twin"));
    CHECK(has(refusal([](Pack&) {},
                      [](const Game& g) {
                          write_file(g.mods / "Config/mod.json", text("{}"));
                          write_file(g.mods / "Config/update/update.rpf/common/data/gameconfig.xml", text("<x/>"));
                      }),
              "gameconfig.xml"));
    CHECK(has(refusal([](Pack&) {},
                      [](const Game& g) { write_file(g.root / "SandLoader.ini", text("[Loader]\nLooseDlc=0\n")); }),
              "LooseDlc=0"));
    // A packed dlc.rpf and a pack the game already ships are not live-interior candidates at all.
    {
        Game game(base / "packed");
        write_file(game.mods / "Packed/mod.json", text("{}"));
        write_file(game.mods / "Packed/update/x64/dlcpacks/packed/dlc.rpf", fixture({{"setup2.xml", text("<x/>")}}));
        Pack shipped("shipped");
        shipped.write(game.mods / "Shipped");
        write_file(game.root / "update/x64/dlcpacks/shipped/dlc.rpf", fixture({}));
        Pack props_only("noint");
        props_only.interior.mlos.clear();
        props_only.interior.content = 1;
        props_only.write(game.mods / "NoInterior");
        auto d = game.discover();
        CHECK(d.live_interiors.empty());
    }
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
// The served YMAP of a generated pack, read back through both archive levels.
Bytes served_map(const fs::path& archive, const sandloader::Crypto& crypto, const std::string& pack,
                 const std::string& map) {
    sandloader::ArchiveFile file(archive);
    auto toc = sandloader::read_toc(file, 0, &crypto, "dlc.rpf", file.size());
    auto inner = toc.entries[*toc.find("x64/levels/gta5/interiors/" + pack + ".rpf")];
    auto nested = sandloader::read_toc(file, inner.offset(), &crypto, pack + ".rpf", inner.length());
    auto entry = nested.entries[*nested.find(map)];
    CHECK(entry.kind == sandloader::EntryKind::resource);
    return file.read(inner.offset() + entry.offset(), entry.stored);
}
void served_bytes() {
    Game game(base / "served");
    Pack pack;
    pack.write(game.mods / "Interior");
    auto original = pack.files.at(pack.archive() + "myint_int.ymap");
    auto crypto = sandloader::Crypto::load(game.root / "SandLoader.keys");
    auto build = [&](bool enabled, bool armed, const std::string& folder) {
        write_file(game.root / "SandLoader.ini", text(enabled ? "" : "[Mod:Interior]\nEnabled=0\n"));
        auto d = game.discover();
        CHECK(package(d, "Interior").enabled == enabled && package(d, "Interior").live_interior);
        sandloader::BuildCacheOptions options;
        options.enabled = false;
        options.live_interiors = armed;
        options.loose_dlc_directory = game.root / folder;
        return std::pair{d, sandloader::build_patches(game.root, d, game.root / "module", false, {}, {}, &options)};
    };
    auto [on_d, on] = build(true, true, "on");
    auto [off_d, off] = build(false, true, "off");
    CHECK(on.diagnostics.empty() && off.diagnostics.empty());
    const auto& on_archive = on.loose_dlc.at(pack.root().substr(0, pack.root().size() - 1));
    const auto& off_archive = off.loose_dlc.at(pack.root().substr(0, pack.root().size() - 1));
    // Identical bytes in both Enabled states (the game's map cache keys on the archive's time and name).
    CHECK(on_archive.lexically_relative(game.root / "on") == off_archive.lexically_relative(game.root / "off"));
    CHECK(sandloader::read_loose(on_archive) == sandloader::read_loose(off_archive));
    auto served = served_map(on_archive, crypto, "myint", "myint_int.ymap");
    CHECK(served != original && served == sandloader::map_data::script_managed(original));
    CHECK(sandloader::map_data::read(served).flags == 1 &&
          sandloader::map_data::read(served_map(on_archive, crypto, "myint", "myint_props.ymap")).flags == 1);
    CHECK(xml_of(game.root, on, "common/data/dlclist.xml").find("dlcpacks:/myint/") != std::string::npos);
    CHECK(xml_of(game.root, off, "common/data/dlclist.xml").find("dlcpacks:/myint/") != std::string::npos);
    // gameconfig.xml reserves the package's interior proxy (300 + 1).
    CHECK(xml_of(game.root, off, "common/data/gameconfig.xml").find("<PoolSize value=\"301\"/>") != std::string::npos);
    // Unarmed hook: today's rules. Disabled is not mounted; enabled is served unchanged; no reservation.
    auto [plain_d, plain] = build(true, false, "plain");
    CHECK(served_map(plain.loose_dlc.at(pack.root().substr(0, pack.root().size() - 1)), crypto, "myint",
                     "myint_int.ymap") == original);
    CHECK(xml_of(game.root, plain, "common/data/gameconfig.xml").find("<PoolSize value=\"300\"/>") !=
          std::string::npos);
    auto [hidden_d, hidden] = build(false, false, "hidden");
    CHECK(hidden.loose_dlc.empty() && hidden.loose_dlc_failures.empty());
    CHECK(std::none_of(hidden.patches.begin(), hidden.patches.end(),
                       [](const auto& p) { return p.path == "update/update.rpf"; }) ||
          xml_of(game.root, hidden, "common/data/dlclist.xml").find("myint") == std::string::npos);
}
void gameconfig_reservation() {
    std::string xml = "<Item><PoolName>InteriorProxy</PoolName><PoolSize "
                      "value=\"300\"/></Item><Item><PoolName>FragmentStore</PoolName><PoolSize value=\"1\"/></Item>";
    auto patched = sandloader::patch_gameconfig(xml, 4);
    CHECK(patched.find("<PoolName>InteriorProxy</PoolName><PoolSize value=\"304\"/>") != std::string::npos);
    CHECK(patched.find("<PoolSize value=\"65000\"/>") != std::string::npos);
    CHECK(sandloader::patch_gameconfig(xml, 0).find("value=\"300\"") != std::string::npos);
    std::string missing = "<Item><PoolName>Other</PoolName><PoolSize value=\"5\"/></Item>";
    CHECK(!sandloader::raise_by(missing, "<PoolName>InteriorProxy</PoolName>", "<PoolSize value=\"", 3) &&
          missing.find("\"5\"") != std::string::npos);
    std::string big = "<PoolName>InteriorProxy</PoolName><PoolSize value=\"2147483647\"/>";
    CHECK(!sandloader::raise_by(big, "<PoolName>InteriorProxy</PoolName>", "<PoolSize value=\"", 1));
}
}  // namespace
int main() {
    try {
        base = fs::temp_directory_path() / ("sandloader-live-interiors-" + std::to_string(std::random_device{}()));
        qualifying_and_mounting();
        refusals();
        served_bytes();
        gameconfig_reservation();
        std::error_code ignored;
        fs::remove_all(base, ignored);
        std::cout << "Live interior classification (" << cases
                  << " cases), served-bytes invariance and proxy reservation passed\n";
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        return 1;
    }
}
