#include "fixtures.hpp"
#include "sandloader/layout.hpp"
#include <iostream>
#include <random>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
void text_file(const sandloader::fs::path& path, std::string_view text) {
    write_file(path, sandloader::Bytes(text.begin(), text.end()));
}
int main() {
    try {
        auto root =
            sandloader::fs::temp_directory_path() / ("sandloader-packages-" + std::to_string(std::random_device{}()));
        auto mods = root / "SandLoader/mods";
        text_file(
            mods / "My Graphics Mod/mod.json",
            R"({"schemaVersion":1,"name":"My Graphics Mod","version":"1.2","author":"Someone","description":"Lighting","image":"resources/preview.png","types":["graphics","weather"]})");
        write_file(mods / "My Graphics Mod/resources/preview.png", {'P'});
        write_file(mods / "My Graphics Mod/resources/fake.rpf/file.bin", {'X'});
        write_file(mods / "My Graphics Mod/update/update.rpf/common/data/gta5.meta", {'G'});
        write_file(mods / "update/update.rpf/common/data/gta5.meta", {'L'});
        // Mods live in <game>/SandLoader/mods; the game folder (loose DLC checks, default SandLoader.ini) is above SandLoader.
        CHECK(mods == sandloader::layout::mods(root));
        auto found = sandloader::discover(mods);
        CHECK(found.game_root == root && found.packages.size() == 1);
        CHECK(sandloader::layout::game_of_mods(root / "sandloader/MODS") == root &&
              sandloader::layout::game_of_mods(root / "other/mods") == root / "other");
        CHECK(found.packages[0].name == "My Graphics Mod" && found.packages[0].version == "1.2");
        CHECK(found.packages[0].author == "Someone" && found.packages[0].description == "Lighting");
        CHECK(found.packages[0].types == std::vector<std::string>({"graphics", "weather"}));
        CHECK(found.packages[0].image == mods / "My Graphics Mod/resources/preview.png");
        CHECK(found.overrides.size() == 1 && found.overrides[0].mod_id == "My Graphics Mod");
        CHECK(found.overrides[0].relative_path == "update/update.rpf/common/data/gta5.meta");
        CHECK(!found.conflicts.empty());
        text_file(root / "SandLoader.ini", "[Mod:My Graphics Mod]\nEnabled=0\nPriority=10\n");
        found = sandloader::discover(mods);
        CHECK(!found.packages[0].enabled && found.overrides.size() == 1 && found.overrides[0].mod_id.empty());
        CHECK(found.candidates.size() == 2);  // Disabled and losing files remain available for live fallback.
        CHECK(found.packages[0].scan_complete);
        auto resolved = sandloader::resolve_overrides(found.candidates);
        CHECK(resolved.size() == 1 && resolved[0].mod_id == "My Graphics Mod");
        text_file(root / "SandLoader.ini", "[Mod:My Graphics Mod]\nEnabled=1\nPriority=-10\n");
        found = sandloader::discover(mods);
        CHECK(found.overrides.size() == 1 && found.overrides[0].mod_id.empty());
        text_file(mods / "Zulu/mod.json", R"({"name":"Weather","priority":-900,"enabled":false})");
        write_file(mods / "Zulu/update/update.rpf/common/data/gta5.meta", {'Z'});
        text_file(root / "settings.ini", "[Mod:My Graphics Mod]\nPriority=100\n");
        found = sandloader::discover(mods, root / "settings.ini");
        CHECK(found.overrides.size() == 1 && found.overrides[0].mod_id == "Zulu");
        CHECK(found.overrides[0].priority == 100);  // Manifest cannot overwrite user settings.
        text_file(root / "settings.ini", "[Mod:My Graphics Mod]\nPriority=200\n");
        found = sandloader::discover(mods, root / "settings.ini");
        CHECK(found.overrides.size() == 1 && found.overrides[0].mod_id == "My Graphics Mod");

        text_file(mods / "Broken/mod.json", "{bad json");
        write_file(mods / "Broken/outer.rpf/leak.bin", {'B'});
        text_file(mods / "Future/mod.json", R"({"schemaVersion":2})");
        write_file(mods / "Future/outer.rpf/leak.bin", {'F'});
        text_file(mods / "Bad Types/mod.json", R"({"types":[12]})");
        write_file(mods / "Bad Types/outer.rpf/leak.bin", {'T'});
        text_file(mods / "Bad Image/mod.json", R"({"image":"../outside.png"})");
        found = sandloader::discover(mods);
        CHECK(found.overrides.size() == 1);
        CHECK(std::count_if(found.packages.begin(), found.packages.end(), [](const auto& p) { return !p.valid; }) == 3);
        auto bad_image = std::find_if(found.packages.begin(), found.packages.end(),
                                      [](const auto& p) { return p.id == "Bad Image"; });
        CHECK(bad_image != found.packages.end() && bad_image->valid && bad_image->image.empty());
        CHECK(found.diagnostics.size() >= 4);
        text_file(root / "settings.ini", "[Mod:Zulu]\nPriority=oops\n");
        found = sandloader::discover(mods, root / "settings.ini");
        CHECK(found.overrides.size() == 1 && found.overrides[0].mod_id == "My Graphics Mod");

        auto hierarchy = root / "hierarchy";
        text_file(hierarchy / "Lower/mod.json", "{}");
        text_file(hierarchy / "Higher/mod.json", "{}");
        text_file(root / "hierarchy.ini", "[Mod:Lower]\nPriority=10\n[Mod:Higher]\nPriority=20\n");
        write_file(hierarchy / "Lower/outer.rpf/child.rpf/file.bin", {'L'});
        write_file(hierarchy / "Higher/outer.rpf/child.rpf", {'H'});
        found = sandloader::discover(hierarchy, root / "hierarchy.ini");
        CHECK(found.overrides.size() == 1 && found.overrides[0].mod_id == "Higher");
        CHECK(found.redirects.empty() && found.watched == std::vector<std::string>({"outer.rpf"}));
        text_file(root / "hierarchy.ini", "[Mod:Lower]\nPriority=30\n[Mod:Higher]\nPriority=20\n");
        found = sandloader::discover(hierarchy, root / "hierarchy.ini");
        CHECK(found.overrides.size() == 2 && found.redirects.empty());

        text_file(hierarchy / "DLC/mod.json", "{}");
        write_file(hierarchy / "DLC/update/x64/dlcpacks/example/dlc.rpf", {'D'});
        found = sandloader::discover(hierarchy, root / "hierarchy.ini");
        CHECK(found.dlc_packs == std::vector<std::string>({"example"}));
        CHECK(std::find(found.watched.begin(), found.watched.end(), "update/update.rpf") != found.watched.end());
        text_file(root / "hierarchy.ini", "[Mod:DLC]\nEnabled=0\n");
        found = sandloader::discover(hierarchy, root / "hierarchy.ini");
        CHECK(found.dlc_packs.empty());
        auto live_mods = root / "live-mods";
        text_file(live_mods / "VisualV/mod.json", "{}");
        write_file(live_mods / "VisualV/update/update.rpf/common/data/visualsettings.dat", {'V'});
        write_file(live_mods / "VisualV/update/update.rpf/common/data/gta5.meta", {'G'});
        write_file(live_mods / "update/update.rpf/common/data/visualsettings.dat", {'L'});
        text_file(root / "live.ini", "[Mod:VisualV]\nEnabled=1\nVisualSettingsEnabled=0\nPriority=200\n");
        // The obsolete VisualSettingsEnabled switch is ignored: the package's visualsettings.dat follows Enabled.
        auto live = sandloader::discover(live_mods, root / "live.ini");
        CHECK(live.packages[0].valid && live.packages[0].enabled);
        CHECK(live.candidates.size() == 3 && live.overrides.size() == 2);
        CHECK(std::any_of(live.overrides.begin(), live.overrides.end(), [](const auto& o) {
            return o.inner_path == "common/data/gta5.meta" && o.mod_id == "VisualV";
        }));
        CHECK(std::any_of(live.overrides.begin(), live.overrides.end(), [](const auto& o) {
            return o.inner_path == "common/data/visualsettings.dat" && o.mod_id == "VisualV";
        }));
        text_file(root / "live.ini", "[Mod:VisualV]\nEnabled=0\nVisualSettingsEnabled=1\nPriority=200\n");
        live = sandloader::discover(live_mods, root / "live.ini");
        CHECK(live.overrides.size() == 1 && live.overrides[0].mod_id.empty() &&
              live.overrides[0].inner_path == "common/data/visualsettings.dat");
        sandloader::Discovery routes;
        routes.packages.push_back({});
        sandloader::add_override(routes, sandloader::classify({}, "common.rpf/one.bin"));
        sandloader::add_override(routes, sandloader::classify({}, "x64/common.rpf/one.bin"));
        CHECK(sandloader::watched_for(routes, "c:/gta/x64/common.rpf") == "x64/common.rpf");
        CHECK(!sandloader::watched_for(routes, "c:/gta/notcommon.rpf"));

        // The old <game>/mods is not read; it is reported only while it has files and SandLoader/mods has none.
        auto game = root / "stranded";
        CHECK(!sandloader::layout::stranded_mods(game));
        sandloader::fs::create_directories(game / "mods/Empty");
        CHECK(!sandloader::layout::stranded_mods(game));
        write_file(game / "mods/Old/update/update.rpf/common/data/gta5.meta", {'O'});
        CHECK(sandloader::layout::stranded_mods(game) == game / "mods" &&
              sandloader::discover(sandloader::layout::mods(game)).candidates.empty());
        sandloader::fs::create_directories(game / "SandLoader/mods/Empty");
        CHECK(sandloader::layout::stranded_mods(game) == game / "mods");
        write_file(game / "SandLoader/mods/New/file.bin", {'N'});
        CHECK(!sandloader::layout::stranded_mods(game));
        auto message = sandloader::layout::stranded_mods_message(game / "mods");
        CHECK(message.find(sandloader::trace_path(game / "mods")) != std::string::npos &&
              message.find("SandLoader\\mods") != std::string::npos);

        auto links = root / "links";
        write_file(links / "update/update.rpf/leak.bin", {'X'});
        if (CreateSymbolicLinkW((links / "update/mod.json").c_str(), (root / "missing.json").c_str(),
                                SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
            auto linked = sandloader::discover(links);
            CHECK(linked.packages.size() == 1 && !linked.packages[0].valid && linked.overrides.empty());
        } else
            std::cout << "Manifest symlink test skipped: Windows does not permit symlink creation\n";
        std::cout << "Package metadata, reserved resources, priority and SandLoader/mods layout tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
