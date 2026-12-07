#include "fixtures.hpp"
#include "sandloader/build_cache.hpp"
#include "sandloader/crypto.hpp"
#include "sandloader/loose_dlc.hpp"
#include <iostream>
#include <random>

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace fs = sandloader::fs;
using sandloader::Bytes;
namespace {
constexpr std::string_view pack_archive = "update/x64/dlcpacks/mypack/dlc.rpf";
Bytes text(std::string_view value) { return Bytes(value.begin(), value.end()); }
// RSC7 header (magic, version, system/graphics flags) and an opaque body.
Bytes resource(std::uint32_t version, std::size_t body) {
    Bytes bytes(16 + body);
    for (auto [at, value] : {std::pair{0u, 0x37435352u}, {4u, version}, {8u, 0x00000123u}, {12u, 0x00000456u}})
        for (unsigned i = 0; i < 4; ++i) bytes[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
    for (std::size_t i = 16; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(i * 7);
    return bytes;
}
void keys(const fs::path& root) {
    fs::create_directories(root / "SandLoader.keys");
    for (auto name : {"aes.bin", "ng-decrypt.bin", "ng-encrypt.bin"})
        fs::copy_file(fs::current_path() / "crypto-fixtures/SandLoader.keys" / name, root / "SandLoader.keys" / name,
                      fs::copy_options::overwrite_existing);
}
void manifest(const fs::path& package) { write_file(package / "mod.json", text("{}")); }
// A complete unpacked pack: XML at the root, a nested archive folder (with a deeper one and a resource) and a packed archive.
struct Pack {
    Bytes setup, content, meta, texture, deep, packed;
};
Pack write_pack(const fs::path& folder) {
    Pack pack;
    pack.setup = text("<SSetupData><deviceName>dlc_mypack</deviceName><nameHash>mypack</nameHash></SSetupData>");
    pack.content =
        text("<CDataFileMgr__ContentsOfDataFileXml><dataFiles>"
             "<Item><filename>dlc_mypack:/%PLATFORM%/vehicles.rpf</filename><fileType>RPF_FILE</fileType></Item>"
             "<Item><filename>dlc_mypack:/%PLATFORM%/packed.rpf</filename><fileType>RPF_FILE</fileType></Item>"
             "<Item><filename>dlc_mypack:/%PLATFORM%/missing.rpf</filename><fileType>RPF_FILE</fileType></Item>"
             "<Item><filename>dlc_mypack:/common/data/handling.meta</filename><fileType>HANDLING_FILE</fileType></Item>"
             "</dataFiles></CDataFileMgr__ContentsOfDataFileXml>");
    pack.meta = Bytes(1300, 'M');
    pack.texture = resource(13, 700);
    pack.deep = text("deep payload");
    pack.packed = fixture({{"inside.bin", {'I'}}});
    write_file(folder / "setup2.xml", pack.setup);
    write_file(folder / "content.xml", pack.content);
    write_file(folder / "common/data/handling.meta", pack.meta);
    write_file(folder / "x64/vehicles.rpf/car.ytd", pack.texture);
    write_file(folder / "x64/vehicles.rpf/inner.rpf/deep.bin", pack.deep);
    write_file(folder / "x64/vehicles.rpf/empty.bin", {});
    write_file(folder / "x64/packed.rpf", pack.packed);
    return pack;
}
std::vector<std::string> capture;
sandloader::Trace tracer() {
    return sandloader::Trace([](std::string_view line) { capture.emplace_back(line); });
}
bool logged(std::string_view needle) {
    return std::any_of(capture.begin(), capture.end(),
                       [&](const auto& line) { return line.find(needle) != std::string::npos; });
}
const sandloader::ArchivePatch* patch(const sandloader::BuildResult& result, std::string_view path) {
    auto found =
        std::find_if(result.patches.begin(), result.patches.end(), [&](const auto& p) { return p.path == path; });
    return found == result.patches.end() ? nullptr : &*found;
}
std::string dlclist(const fs::path& root, const sandloader::BuildResult& result) {
    auto stock = sandloader::read_loose(root / "update/update.rpf");
    auto update = patch(result, "update/update.rpf");
    CHECK(update);
    write_file(root / "observed-update.rpf", materialize(stock, *update));
    sandloader::ArchiveFile file(root / "observed-update.rpf");
    auto toc = sandloader::read_toc(file, 0);
    auto bytes = sandloader::read_binary(file, toc, *toc.find("common/data/dlclist.xml"));
    return {bytes.begin(), bytes.end()};
}
void stock_game(const fs::path& root) {
    keys(root);
    write_file(root / "update/update.rpf",
               update_fixture("<Paths>\n</Paths>", "<PoolName>FragmentStore</PoolName><PoolSize value=\"1\"/>"));
    write_file(root / "outer.rpf", fixture({{"file.bin", Bytes(40, 'S')}, {"keep.bin", {'K'}}}));
}

void discovery_and_layout(const fs::path& root) {
    stock_game(root);
    auto mods = root / "SandLoader/mods";
    manifest(mods / "Cars");
    auto pack = write_pack(mods / "Cars" / fs::path(pack_archive));
    manifest(mods / "Edit");
    write_file(mods / "Edit/outer.rpf/file.bin", Bytes(40, 'E'));
    auto found = sandloader::discover(mods);
    CHECK(found.loose_dlc.size() == 1);
    const auto& loose = found.loose_dlc[0];
    CHECK(loose.archive_path == pack_archive && loose.pack == "mypack" && loose.skipped.empty() &&
          loose.files.size() == 7);
    CHECK(std::is_sorted(loose.files.begin(), loose.files.end(),
                         [](const auto& a, const auto& b) { return a.relative_path < b.relative_path; }));
    // Only the declared archive that the pack lacks is reported.
    CHECK(loose.warnings.size() == 1 && loose.warnings[0].find("missing.rpf") != std::string::npos);
    CHECK(found.dlc_packs == std::vector<std::string>({"mypack"}));
    CHECK(std::find(found.watched.begin(), found.watched.end(), "update/update.rpf") != found.watched.end());
    CHECK(std::find(found.watched.begin(), found.watched.end(), std::string(pack_archive)) == found.watched.end());
    CHECK(found.overrides.size() == 1 && found.overrides[0].relative_path == "outer.rpf/file.bin");
    CHECK(found.redirects.empty());
    CHECK(sandloader::loose_dlc_for(found, "c:/games/gta v/update/x64/dlcpacks/mypack/dlc.rpf") == &loose);
    CHECK(!sandloader::loose_dlc_for(found, "c:/games/gta v/update/x64/dlcpacks/mypack/notdlc.rpf"));
    CHECK(!sandloader::loose_dlc_for(found, "c:/games/gta v/update/x64/dlcpacks/mypack/dlc.rpf", true));
    // Live toggles: any file inside the new pack needs a restart, even from a disabled package's candidates.
    auto member = std::find_if(found.candidates.begin(), found.candidates.end(),
                               [](const auto& f) { return f.relative_path.ends_with("car.ytd"); });
    CHECK(member != found.candidates.end() && sandloader::loose_dlc_target(found, *member) == "mypack");
    CHECK(!sandloader::loose_dlc_target(found, found.overrides[0]));
    CHECK(sandloader::loose_dlc_pack_name("update/x64/dlcpacks/a/dlc.rpf") == "a");
    CHECK(!sandloader::loose_dlc_pack_name("update/x64/notdlcpacks/a/dlc.rpf") &&
          !sandloader::loose_dlc_pack_name("update/x64/dlcpacks/dlc.rpf"));

    capture.clear();
    auto result = sandloader::build_patches(root, found, {}, false, tracer());
    CHECK(result.diagnostics.empty() && result.failed_archives.empty() && result.loose_dlc_failures.empty());
    CHECK(result.loose_dlc.size() == 1 && logged("SL105 LOOSE DLC ready pack=mypack") && logged("reused=false"));
    const auto archive = result.loose_dlc.at(std::string(pack_archive));
    CHECK(archive.filename() == "dlc.rpf" && archive.parent_path().parent_path() == root / "SandLoader/cache/loosedlc");
    CHECK(fs::exists(archive.parent_path() / "build.txt"));
    CHECK(dlclist(root, result) == "<Paths>\n\t\t<Item>dlcpacks:/mypack/</Item>\r\n</Paths>");
    // The stock-archive edit composes exactly as without the loose pack.
    auto edit_only = found;
    edit_only.loose_dlc.clear();
    edit_only.dlc_packs.clear();
    auto plain = sandloader::build_patches(root, edit_only, root / "plain", false);
    auto stock = sandloader::read_loose(root / "outer.rpf");
    CHECK(patch(result, "outer.rpf") && patch(plain, "outer.rpf"));
    CHECK(materialize(stock, *patch(result, "outer.rpf")) == materialize(stock, *patch(plain, "outer.rpf")));

    // Read the generated archive back with the project's own reader.
    auto crypto = sandloader::Crypto::load(root / "SandLoader.keys");
    sandloader::ArchiveFile file(archive);
    CHECK(file.size() % 512 == 0);
    bool rejected = false;
    try {
        sandloader::read_toc(file, 0);
    } catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected);  // NG tables: unreadable without key material
    auto toc = sandloader::read_toc(file, 0, &crypto, "dlc.rpf", file.size());
    CHECK(toc.encryption == sandloader::rpf_ng);
    const auto& root_dir = toc.entries[0];
    for (auto i = root_dir.first + 1; i < root_dir.first + root_dir.count; ++i) CHECK(toc.name(i - 1) < toc.name(i));
    auto read = [&](const sandloader::Toc& in, std::string_view path, std::uint64_t base) {
        auto index = in.find(path);
        CHECK(index);
        return sandloader::read_binary(file, in, *index, base, &crypto);
    };
    CHECK(read(toc, "setup2.xml", 0) == pack.setup && read(toc, "content.xml", 0) == pack.content);
    CHECK(read(toc, "common/data/handling.meta", 0) == pack.meta);
    CHECK(read(toc, "x64/packed.rpf", 0) == pack.packed);
    auto vehicles = toc.entries[*toc.find("x64/vehicles.rpf")];
    CHECK(vehicles.kind == sandloader::EntryKind::binary && !vehicles.stored && !vehicles.encrypted);
    auto nested = sandloader::read_toc(file, vehicles.offset(), &crypto, "vehicles.rpf", vehicles.length());
    CHECK(nested.encryption == sandloader::rpf_ng);
    auto texture = nested.entries[*nested.find("car.ytd")];
    CHECK(texture.kind == sandloader::EntryKind::resource && texture.stored == pack.texture.size());
    CHECK(texture.system_flags == 0x123 && texture.graphics_flags == 0x456);
    CHECK(file.read(vehicles.offset() + texture.offset(), pack.texture.size()) == pack.texture);
    auto empty = nested.entries[*nested.find("empty.bin")];
    CHECK(empty.kind == sandloader::EntryKind::binary && !empty.size && !empty.blocks);
    auto inner = nested.entries[*nested.find("inner.rpf")];
    auto deep = sandloader::read_toc(file, vehicles.offset() + inner.offset(), &crypto, "inner.rpf", inner.length());
    CHECK(read(deep, "deep.bin", vehicles.offset() + inner.offset()) == pack.deep);
    CHECK(vehicles.offset() + vehicles.length() <= file.size() && inner.offset() + inner.length() <= vehicles.length());
}

void determinism_and_reuse(const fs::path& root) {
    stock_game(root);
    auto mods = root / "SandLoader/mods";
    write_pack(mods / fs::path(pack_archive));
    auto found = sandloader::discover(mods);
    CHECK(found.packages.empty() && found.loose_dlc.size() == 1);
    // Loose-only discovery also registers the pack and watches update.rpf for the generated dlclist.
    CHECK(std::find(found.watched.begin(), found.watched.end(), "update/update.rpf") != found.watched.end());
    sandloader::BuildCacheOptions off;
    off.enabled = false;
    off.loose_dlc_directory = root / "first";
    auto first = sandloader::build_patches(root, found, root / "module", false, {}, {}, &off);
    off.loose_dlc_directory = root / "second";
    auto second = sandloader::build_patches(root, found, root / "module", false, {}, {}, &off);
    const auto& a = first.loose_dlc.at(std::string(pack_archive));
    const auto& b = second.loose_dlc.at(std::string(pack_archive));
    CHECK(a.lexically_relative(root / "first") == b.lexically_relative(root / "second"));
    CHECK(sandloader::read_loose(a) == sandloader::read_loose(b));
    CHECK(dlclist(root, first).find("dlcpacks:/mypack/") != std::string::npos);

    sandloader::BuildCacheOptions on;
    on.directory = root / "cache";
    on.loose_dlc_directory = root / "generated";
    capture.clear();
    auto built = sandloader::build_patches(root, found, root / "module", false, tracer(), {}, &on);
    const auto archive = built.loose_dlc.at(std::string(pack_archive));
    CHECK(logged("reused=false") && sandloader::read_loose(archive) == sandloader::read_loose(a));
    auto written = fs::last_write_time(archive);
    capture.clear();
    auto again = sandloader::build_patches(root, found, root / "module", false, tracer(), {}, &on);
    CHECK(logged("reused=true") && !logged("reused=false"));
    CHECK(again.loose_dlc.at(std::string(pack_archive)) == archive && fs::last_write_time(archive) == written);
    // A damaged output is rebuilt in place.
    {
        std::fstream damage(archive, std::ios::binary | std::ios::in | std::ios::out);
        damage.seekp(600);
        damage.put('X');
    }
    capture.clear();
    sandloader::build_patches(root, found, root / "module", false, tracer(), {}, &on);
    CHECK(logged("reused=false") && sandloader::read_loose(archive) == sandloader::read_loose(a));
    // Changing an input changes the key: a new folder replaces (and prunes) the old one.
    write_file(mods / fs::path(pack_archive) / "common/data/handling.meta", Bytes(1301, 'N'));
    capture.clear();
    auto changed = sandloader::build_patches(root, found, root / "module", false, tracer(), {}, &on);
    const auto& rebuilt = changed.loose_dlc.at(std::string(pack_archive));
    CHECK(logged("reused=false") && rebuilt != archive && !fs::exists(archive.parent_path()) && fs::exists(rebuilt));
    auto crypto = sandloader::Crypto::load(root / "SandLoader.keys");
    sandloader::ArchiveFile file(rebuilt);
    auto toc = sandloader::read_toc(file, 0, &crypto, "dlc.rpf", file.size());
    CHECK(sandloader::read_binary(file, toc, *toc.find("common/data/handling.meta")) == Bytes(1301, 'N'));
}

void isolation_and_priorities(const fs::path& root) {
    stock_game(root);
    auto mods = root / "SandLoader/mods";
    manifest(mods / "Edit");
    write_file(mods / "Edit/outer.rpf/file.bin", Bytes(40, 'E'));
    manifest(mods / "Broken");
    write_file(mods / "Broken/update/x64/dlcpacks/broken/dlc.rpf/setup2.xml", text("<SSetupData/>"));
    write_file(mods / "Broken/update/x64/dlcpacks/broken/dlc.rpf/content.xml", text("<x/>"));
    write_file(mods / "Broken/update/x64/dlcpacks/broken/dlc.rpf/x64/bad.ytd", text("not a resource"));
    // A packed x64/a.rpf and, from a later package, an unpacked one cannot both become the same entry.
    manifest(mods / "Mixed");
    write_file(mods / "Mixed/update/x64/dlcpacks/mixed/dlc.rpf/x64/a.rpf", fixture({}));
    manifest(mods / "Mixed Folder");
    write_file(mods / "Mixed Folder/update/x64/dlcpacks/mixed/dlc.rpf/x64/a.rpf/b.bin", {'B'});
    manifest(mods / "Loose A");
    manifest(mods / "Loose B");
    write_file(mods / "Loose A/update/x64/dlcpacks/shared/dlc.rpf/setup2.xml", text("<SSetupData>A</SSetupData>"));
    write_file(mods / "Loose A/update/x64/dlcpacks/shared/dlc.rpf/content.xml", text("<A/>"));
    write_file(mods / "Loose B/update/x64/dlcpacks/shared/dlc.rpf/content.xml", text("<B/>"));
    write_file(root / "SandLoader.ini", text("[Mod:Loose A]\nPriority=10\n[Mod:Loose B]\nPriority=20\n"));
    capture.clear();
    auto found = sandloader::discover(mods);
    CHECK(found.loose_dlc.size() == 3);
    auto pack = [&](std::string_view name) {
        auto at =
            std::find_if(found.loose_dlc.begin(), found.loose_dlc.end(), [&](const auto& p) { return p.pack == name; });
        CHECK(at != found.loose_dlc.end());
        return *at;
    };
    CHECK(pack("broken").skipped.empty() && pack("shared").skipped.empty());
    CHECK(pack("mixed").skipped.find("mixes a packed and an unpacked x64/a.rpf") != std::string::npos);
    CHECK(pack("shared").files.size() == 2 && pack("shared").warnings.empty());
    CHECK(std::any_of(found.conflicts.begin(), found.conflicts.end(), [](const auto& c) {
        return c.find("dlcpacks/shared/dlc.rpf/content.xml winner=Loose B") != std::string::npos;
    }));
    CHECK(found.dlc_packs == std::vector<std::string>({"broken", "shared"}));
    auto result = sandloader::build_patches(root, found, {}, false, tracer());
    // The broken pack is skipped alone: no package-composition rejection, the other pack and the stock edit publish.
    CHECK(result.diagnostics.empty() && result.failed_archives.empty());
    CHECK(result.loose_dlc_failures.size() == 1 &&
          result.loose_dlc_failures[0].find("bad.ytd: resource requires an RSC7 header") != std::string::npos);
    CHECK(logged("WARN SL195 LOOSE DLC pack=broken"));
    CHECK(result.loose_dlc.size() == 1 && result.loose_dlc.contains("update/x64/dlcpacks/shared/dlc.rpf"));
    CHECK(patch(result, "outer.rpf"));
    CHECK(dlclist(root, result) == "<Paths>\n\t\t<Item>dlcpacks:/shared/</Item>\r\n</Paths>");
    auto crypto = sandloader::Crypto::load(root / "SandLoader.keys");
    sandloader::ArchiveFile file(result.loose_dlc.at("update/x64/dlcpacks/shared/dlc.rpf"));
    auto toc = sandloader::read_toc(file, 0, &crypto, "dlc.rpf", file.size());
    CHECK(sandloader::read_binary(file, toc, *toc.find("content.xml")) == text("<B/>"));
    CHECK(sandloader::read_binary(file, toc, *toc.find("setup2.xml")) == text("<SSetupData>A</SSetupData>"));
    // Stock-archive atomicity is unchanged: a failing stock edit still rejects every package archive.
    write_file(mods / "Edit/outer.rpf/missing.rpf/x.bin", {'X'});
    auto rejected = sandloader::build_patches(root, sandloader::discover(mods), {}, false);
    CHECK(!rejected.failed_archives.empty() && rejected.patches.empty());
    std::filesystem::remove_all(mods / "Edit/outer.rpf/missing.rpf");

    // Whole-RPF masking: a higher-priority packed dlc.rpf hides the unpacked pack; a lower one becomes its base.
    manifest(mods / "Packed");
    write_file(mods / "Packed/update/x64/dlcpacks/shared/dlc.rpf", fixture({{"setup2.xml", text("<P/>")}}));
    write_file(root / "SandLoader.ini",
               text("[Mod:Loose A]\nPriority=10\n[Mod:Loose B]\nPriority=20\n[Mod:Packed]\nPriority=30\n"));
    found = sandloader::discover(mods);
    CHECK(
        std::none_of(found.loose_dlc.begin(), found.loose_dlc.end(), [](const auto& p) { return p.pack == "shared"; }));
    CHECK(found.redirects.contains("update/x64/dlcpacks/shared/dlc.rpf"));
    CHECK(std::any_of(found.conflicts.begin(), found.conflicts.end(), [](const auto& c) {
        return c.find("whole_archive=update/x64/dlcpacks/shared/dlc.rpf") != std::string::npos;
    }));
    write_file(root / "SandLoader.ini",
               text("[Mod:Loose A]\nPriority=10\n[Mod:Loose B]\nPriority=20\n[Mod:Packed]\nPriority=5\n"));
    found = sandloader::discover(mods);
    CHECK(
        std::none_of(found.loose_dlc.begin(), found.loose_dlc.end(), [](const auto& p) { return p.pack == "shared"; }));
    CHECK(std::count_if(found.overrides.begin(), found.overrides.end(), [](const auto& o) {
              return o.archive_path == "update/x64/dlcpacks/shared/dlc.rpf" && !o.inner_path.empty();
          }) == 2);

    // [Loader] LooseDlc=0 ignores unpacked packs without registering them.
    write_file(root / "SandLoader.ini", text("[Loader]\nLooseDlc=0\n[Mod:Packed]\nEnabled=0\n"));
    found = sandloader::discover(mods);
    CHECK(!found.loose_dlc_enabled && found.loose_dlc.size() == 3);
    CHECK(
        std::all_of(found.loose_dlc.begin(), found.loose_dlc.end(), [](const auto& p) { return !p.skipped.empty(); }));
    CHECK(found.dlc_packs.empty() && found.overrides.size() == 1);
    result = sandloader::build_patches(root, found, {}, false);
    CHECK(result.loose_dlc.empty() && result.loose_dlc_failures.empty() && result.diagnostics.empty());
}
}  // namespace
int main() {
    try {
        auto base = fs::temp_directory_path() / ("sandloader-loose-dlc-" + std::to_string(std::random_device{}()));
        discovery_and_layout(base / "layout");
        determinism_and_reuse(base / "reuse");
        isolation_and_priorities(base / "isolation");
        std::error_code ignored;
        fs::remove_all(base, ignored);
        std::cout << "Loose DLC discovery, archive layout, reuse, isolation and priority tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
