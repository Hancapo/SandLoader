#include "sandloader/cache.hpp"
#include <windows.h>
#include <iostream>
#include <stdexcept>
#include "fixtures.hpp"
#include <random>
#include <cstring>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
void archive_group_conflict(const sandloader::fs::path& root) {
    write_test_crypto(root);
    auto disk = fixture({{"file.bin", sandloader::Bytes(8, 'O')}});
    write_file(root / "GTA5_Enhanced.exe", {});
    write_file(root / "a.rpf", disk);
    write_file(root / "i.rpf", disk);
    sandloader::Bytes cache(512);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    cache[16] = 1;
    std::copy_n(disk.begin(), 80, cache.begin() + 64);
    write_file(root / "rpf.cache", cache);
    sandloader::Discovery mods;
    for (auto name : {"a.rpf", "i.rpf"}) {
        auto mod = sandloader::classify({}, std::string(name) + "/file.bin");
        mod.generated = sandloader::Bytes(name[0] == 'a' ? 300 : 600, 'X');
        sandloader::add_override(mods, std::move(mod));
    }
    auto result = sandloader::build_patches(root, mods);
    CHECK(result.diagnostics.empty() && result.patches.size() == 2);
    // Both keys collide in the initial MSVC bucket; i is processed before a.
    CHECK(result.patches[0].path == "i.rpf" && result.patches[1].path == "a.rpf");
    auto committed = sandloader::read_loose(result.patched_cache);
    std::uint32_t size = 0;
    std::memcpy(&size, committed.data() + 64 + 32 + 8, 4);
    CHECK(size == 300);
    CHECK(sandloader::read_loose(root / "rpf.cache") == cache);
    CHECK(sandloader::read_loose(root / "a.rpf") == disk && sandloader::read_loose(root / "i.rpf") == disk);
    auto addition = sandloader::classify({}, "a.rpf/new.bin");
    addition.generated = sandloader::Bytes(300, 'X');
    mods.overrides[0] = std::move(addition);
    result = sandloader::build_patches(root, mods);
    CHECK(result.diagnostics.empty() && result.patches[0].path == "i.rpf" && result.patches[1].path == "a.rpf");
    committed = sandloader::read_loose(result.patched_cache);
    CHECK(committed[64 + 4] == 3);
    std::memcpy(&size, committed.data() + 64 + 32 + 8, 4);
    CHECK(size == 600);
    CHECK(sandloader::read_loose(root / "rpf.cache") == cache);
}
void partial_cache(const sandloader::fs::path& root) {
    write_test_crypto(root);
    auto disk = fixture({{"a.bin", sandloader::Bytes(8, 'O')},
                         {"b.bin", sandloader::Bytes(8, 'O')},
                         {"c.bin", sandloader::Bytes(8, 'O')},
                         {"d.bin", sandloader::Bytes(8, 'O')}});
    write_file(root / "GTA5_Enhanced.exe", {});
    write_file(root / "outer.rpf", disk);
    sandloader::Bytes cache(144);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    cache[16] = 1;
    std::copy_n(disk.begin(), 80, cache.begin() + 64);
    write_file(root / "rpf.cache", cache);
    sandloader::Discovery mods;
    for (auto [name, size] : {std::pair{"a.bin", 16}, {"d.bin", 20}}) {
        auto mod = sandloader::classify({}, std::string("outer.rpf/") + name);
        mod.generated = sandloader::Bytes(size, 'N');
        sandloader::add_override(mods, std::move(mod));
    }
    auto result = sandloader::build_patches(root, mods);
    CHECK(result.diagnostics.empty() && result.patches.size() == 1 && !result.patched_cache.empty());
    auto committed = sandloader::read_loose(result.patched_cache);
    CHECK(committed.size() == cache.size());
    std::uint32_t size = 0;
    std::memcpy(&size, committed.data() + 64 + 32 + 8, 4);
    CHECK(size == 16);
    write_file(root / "patched.rpf", materialize(disk, result.patches[0]));
    sandloader::ArchiveFile file(root / "patched.rpf");
    auto toc = sandloader::read_toc(file, 0);
    CHECK(sandloader::read_binary(file, toc, 1) == sandloader::Bytes(16, 'N'));
    CHECK(sandloader::read_binary(file, toc, 4) == sandloader::Bytes(20, 'N'));
    CHECK(sandloader::read_loose(root / "rpf.cache") == cache);
    auto addition = sandloader::classify({}, "outer.rpf/new.bin");
    addition.generated = sandloader::Bytes(24, 'A');
    sandloader::add_override(mods, std::move(addition));
    result = sandloader::build_patches(root, mods);
    CHECK(result.patches.size() == 1 && !result.patched_cache.empty());
    CHECK(result.diagnostics.size() == 1 &&
          result.diagnostics[0].find("additions exceed TOC room") != std::string::npos);
    committed = sandloader::read_loose(result.patched_cache);
    std::memcpy(&size, committed.data() + 64 + 32 + 8, 4);
    CHECK(size == 16);
    CHECK(result.patches[0].spans[2].offset == disk.size());
    CHECK(result.patches[0].spans[2].bytes == sandloader::Bytes(24, 'A'));
    write_file(root / "fallback.rpf", materialize(disk, result.patches[0]));
    sandloader::ArchiveFile fallback(root / "fallback.rpf");
    auto fallback_toc = sandloader::read_toc(fallback, 0);
    CHECK(!fallback_toc.find("new.bin"));
    CHECK(sandloader::read_binary(fallback, fallback_toc, 1) == sandloader::Bytes(16, 'N'));
    CHECK(sandloader::read_binary(fallback, fallback_toc, 4) == sandloader::Bytes(20, 'N'));
    CHECK(sandloader::read_loose(root / "rpf.cache") == cache);
}
void short_archive_signature(const sandloader::fs::path& root) {
    for (bool nested : {false, true}) {
        auto directory = root / (nested ? "nested" : "root");
        write_test_crypto(directory);
        auto child = fixture({{"file.bin", {}}});
        child.resize(64);
        auto disk = nested ? fixture({{"child.rpf", child}}) : child;
        auto base = nested ? 512u : 0u;
        disk.resize(base + child.size());
        write_file(directory / "outer.rpf", disk);
        write_file(directory / "GTA5_Enhanced.exe", {});
        sandloader::Bytes cache(256);
        cache[0] = 'H';
        cache[1] = 'S';
        cache[2] = 'H';
        cache[3] = 'R';
        write_file(directory / "rpf.cache", cache);
        auto target = nested ? "outer.rpf/child.rpf/" : "outer.rpf/";
        sandloader::Discovery mods;
        for (auto name : {"file.bin", "new.bin"}) {
            auto mod = sandloader::classify({}, std::string(target) + name);
            mod.generated = sandloader::Bytes(16, 'N');
            sandloader::add_override(mods, std::move(mod));
        }
        auto result = sandloader::build_patches(directory, mods);
        CHECK(result.patches.size() == 1 && result.patched_cache.empty());
        CHECK(result.diagnostics.size() == 2);
        CHECK(std::all_of(result.diagnostics.begin(), result.diagnostics.end(),
                          [](const auto& message) { return message.find("cached TOC missing") != std::string::npos; }));
        CHECK(result.patches[0].spans.size() == 2);
        write_file(directory / "patched.rpf", materialize(disk, result.patches[0]));
        sandloader::ArchiveFile file(directory / "patched.rpf");
        auto toc = sandloader::read_toc(file, base);
        CHECK(!toc.find("new.bin"));
        CHECK(sandloader::read_binary(file, toc, 1, base) == sandloader::Bytes(16, 'N'));
        CHECK(sandloader::read_loose(directory / "outer.rpf") == disk);
        CHECK(sandloader::read_loose(directory / "rpf.cache") == cache);
    }
}
void generated_xml_files(const sandloader::fs::path& root, const sandloader::fs::path& local) {
    write_test_crypto(root);
    const std::string dlc = "<Paths>\n</Paths>", config = "<PoolName>FragmentStore</PoolName><PoolSize value=\"1\"/>";
    const std::string changed_dlc = "<Paths>\n\t\t<Item>dlcpacks:/car/</Item>\r\n</Paths>";
    const std::string changed_config = "<PoolName>FragmentStore</PoolName><PoolSize value=\"65000\"/>";
    auto disk = update_fixture(dlc, config);
    write_file(root / "update/update.rpf", disk);
    sandloader::Discovery mods;
    sandloader::add_override(mods, sandloader::classify({}, "update/x64/dlcpacks/car/dlc.rpf"));
    auto module = root / "module", fallback = local / "SandLoader/cache";
    auto result = sandloader::build_patches(root, mods, module);
    CHECK(result.diagnostics.empty());
    CHECK(sandloader::read_loose(module / "SandLoader/cache/dlclist.xml") ==
          sandloader::Bytes(changed_dlc.begin(), changed_dlc.end()));
    CHECK(sandloader::read_loose(module / "SandLoader/cache/gameconfig.xml") ==
          sandloader::Bytes(changed_config.begin(), changed_config.end()));
    CHECK(!sandloader::fs::exists(root / "SandLoader/cache/dlclist.xml") && mods.watched.empty());
    auto blocked = root / "blocked-output";
    sandloader::fs::create_directories(blocked / "SandLoader/cache/dlclist.xml");
    write_file(fallback / "dlclist.xml", {'K'});
    result = sandloader::build_patches(root, mods, blocked);
    CHECK(result.patches.size() == 1 && result.diagnostics.size() == 1);
    CHECK(result.diagnostics[0].find("generated XML temporary file open failed") != std::string::npos);
    CHECK(sandloader::read_loose(fallback / "dlclist.xml") == sandloader::Bytes{'K'});
    write_file(root / "xml-fallback.rpf", materialize(disk, result.patches[0]));
    sandloader::ArchiveFile file(root / "xml-fallback.rpf");
    auto toc = sandloader::read_toc(file, 0);
    CHECK(sandloader::read_binary(file, toc, 3) == sandloader::Bytes(dlc.begin(), dlc.end()));
    CHECK(sandloader::read_binary(file, toc, 4) == sandloader::Bytes(changed_config.begin(), changed_config.end()));
    auto blocked_probe = root / "blocked-probe";
    sandloader::fs::create_directories(blocked_probe / "SandLoader/cache/.w");
    result = sandloader::build_patches(root, mods, blocked_probe);
    CHECK(result.diagnostics.empty());
    CHECK(sandloader::read_loose(fallback / "dlclist.xml") ==
          sandloader::Bytes(changed_dlc.begin(), changed_dlc.end()));
    CHECK(sandloader::read_loose(fallback / "gameconfig.xml") ==
          sandloader::Bytes(changed_config.begin(), changed_config.end()));
    mods.suppress_dlclist = true;
    write_file(module / "SandLoader/cache/dlclist.xml", {'K'});
    result = sandloader::build_patches(root, mods, module);
    CHECK(result.diagnostics.empty());
    CHECK(sandloader::read_loose(module / "SandLoader/cache/dlclist.xml") == sandloader::Bytes{'K'});
    CHECK(sandloader::read_loose(root / "update/update.rpf") == disk);
    auto unavailable = root / "unavailable-local";
    sandloader::fs::create_directories(unavailable / "SandLoader/cache/.w");
    CHECK(SetEnvironmentVariableW(L"LOCALAPPDATA", unavailable.c_str()));
    mods.suppress_dlclist = false;
    write_test_crypto(root / "missing-stock");
    result = sandloader::build_patches(root / "missing-stock", mods, blocked_probe);
    CHECK(SetEnvironmentVariableW(L"LOCALAPPDATA", local.c_str()));
    CHECK(result.patches.empty() && result.diagnostics.size() == 2);
    CHECK(std::all_of(result.diagnostics.begin(), result.diagnostics.end(), [](const auto& error) {
        return error.find("no writable patch directory") != std::string::npos;
    }));
}
// Patch directory candidates (SandLoader/cache, then %LOCALAPPDATA%/SandLoader/cache) and the hook-side test that keeps
// reads of the loader's own generated files from being rerouted to the patched rpf.cache.
void patch_directory_paths(const sandloader::fs::path& root, const sandloader::fs::path& local) {
    auto module = root / "Game Folder";
    auto candidates = sandloader::patch_directory_candidates(module);
    CHECK(candidates.size() == 2 && candidates[0] == module / "SandLoader" / "cache" &&
          candidates[1] == local / "SandLoader" / "cache");
    auto keys = sandloader::patch_directory_keys(module);
    auto game = sandloader::trace_path(module), appdata = sandloader::trace_path(local);
    CHECK(keys.size() == 2 && keys[0] == sandloader::normalize(game) + "/sandloader/cache/" &&
          keys[1] == sandloader::normalize(appdata) + "/sandloader/cache/");
    auto inside = [&](const std::string& path) {
        return sandloader::in_patch_directory(sandloader::normalize_hook_path(path), keys);
    };
    auto upper = [](std::string text) {
        for (auto& c : text)
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        return text;
    };
    CHECK(inside(game + "\\SandLoader\\cache\\rpf.cache"));
    CHECK(inside(upper(game) + "/SANDLOADER/CACHE/RPF.CACHE"));
    CHECK(inside(game + "\\SandLoader\\\\cache//rpf.cache"));
    CHECK(inside("\\\\?\\" + game + "\\SandLoader\\cache\\live\\12-34\\1\\SandLoader\\cache\\rpf.cache"));
    CHECK(inside("\\??\\" + game + "\\SandLoader\\Cache\\rpf.cache"));
    CHECK(inside(appdata + "\\SandLoader\\cache\\rpf.cache"));
    for (auto outside :
         {game + "\\rpf.cache", game + "\\SandLoader\\rpf.cache", game + "\\SandLoader\\cache2\\rpf.cache",
          game + "\\.tmp\\rpf.cache", game + "\\SandLoader.live\\1-2\\rpf.cache",
          appdata + "\\looseloader\\.tmp\\rpf.cache", "x" + game + "\\SandLoader\\cache\\rpf.cache",
          std::string("SandLoader\\cache\\rpf.cache"), std::string()})
        CHECK(!inside(outside));
    CHECK(!sandloader::in_patch_directory(game + "\\SandLoader\\cache\\rpf.cache", {}));
    // Without %LOCALAPPDATA% only the folder beside the module remains.
    CHECK(SetEnvironmentVariableW(L"LOCALAPPDATA", nullptr));
    CHECK(sandloader::patch_directory_candidates(module).size() == 1 &&
          sandloader::patch_directory_keys(module).size() == 1);
    CHECK(SetEnvironmentVariableW(L"LOCALAPPDATA", local.c_str()));
}
int main() {
    try {
        sandloader::Bytes cache(512);
        cache[0] = 'H';
        cache[1] = 'S';
        cache[2] = 'H';
        cache[3] = 'R';
        cache[16] = 3;
        sandloader::Bytes prefix(64);
        for (unsigned i = 0; i < 64; ++i) prefix[i] = static_cast<std::uint8_t>(i + 1);
        std::copy(prefix.begin(), prefix.end(), cache.begin() + 96);
        CHECK(sandloader::find_cached_toc(cache, prefix) == 80);
        cache[240] = 0x37;
        cache[241] = 0x46;
        cache[242] = 0x50;
        cache[243] = 0x52;
        CHECK(sandloader::cached_toc_room(cache, 80, 80) == 160);
        sandloader::restamp_cache(cache);
        auto first = cache;
        std::uint64_t digest = 0;
        std::memcpy(&digest, cache.data() + 8, 8);
        // Independently computed restamp digest for this exact fixture.
        CHECK(digest == 0x19e9d3aab7754891);
        sandloader::restamp_cache(cache);
        CHECK(cache == first);
        cache[200] ^= 1;
        sandloader::restamp_cache(cache);
        CHECK(!std::equal(cache.begin() + 8, cache.begin() + 16, first.begin() + 8));
        bool rejected = false;
        try {
            sandloader::Bytes short_cache(64);
            sandloader::restamp_cache(short_cache);
        } catch (const std::runtime_error&) { rejected = true; }
        CHECK(rejected);
        auto root = sandloader::fs::current_path() / "cache-fixtures";
        write_test_crypto(root);
        auto local = root / "local-appdata";
        CHECK(SetEnvironmentVariableW(L"LOCALAPPDATA", local.c_str()));
        auto blocked_probe = root / "blocked-probe";
        sandloader::fs::create_directories(blocked_probe / "SandLoader/cache/.w");
        auto fallback = local / "SandLoader/cache/rpf.cache";
        CHECK(sandloader::commit_cache(blocked_probe, cache) == fallback);
        CHECK(sandloader::read_loose(fallback) == cache);
        CHECK(sandloader::fs::is_directory(blocked_probe / "SandLoader/cache/.w"));
        auto blocked_output = root / "blocked-output";
        sandloader::fs::create_directories(blocked_output / "SandLoader/cache/rpf.cache.new");
        write_file(blocked_output / "SandLoader/cache/rpf.cache", first);
        rejected = false;
        try {
            sandloader::commit_cache(blocked_output, first);
        } catch (const std::runtime_error&) { rejected = true; }
        CHECK(rejected && sandloader::read_loose(fallback) == cache);
        CHECK(sandloader::read_loose(blocked_output / "SandLoader/cache/rpf.cache") == first);
        CHECK(!sandloader::fs::exists(blocked_output / "SandLoader/cache/.w"));
        auto child = fixture({{"file.bin", sandloader::Bytes(8, 'O')}});
        auto disk = fixture({{"child.rpf", child}});
        write_file(root / "GTA5_Enhanced.exe", {});
        write_file(root / "outer.rpf", disk);
        // Embedded original TOCs, separated by reserved cache slots.
        cache.assign(2048, 0);
        cache[0] = 'H';
        cache[1] = 'S';
        cache[2] = 'H';
        cache[3] = 'R';
        cache[16] = 2;
        std::copy_n(disk.begin(), 80, cache.begin() + 64);
        std::copy_n(child.begin(), 80, cache.begin() + 512);
        write_file(root / "rpf.cache", cache);
        sandloader::Bytes grown(1536);
        std::mt19937 random(81);
        for (auto& b : grown) b = static_cast<std::uint8_t>(random());
        write_file(root / "grown.bin", grown);
        sandloader::Discovery mods;
        sandloader::add_override(mods, sandloader::classify(root / "grown.bin", "outer.rpf/child.rpf/file.bin"));
        auto module_root = root / "module";
        auto result = sandloader::build_patches(root, mods, module_root);
        CHECK(result.diagnostics.empty());
        CHECK(result.patched_cache == module_root / "SandLoader/cache/rpf.cache");
        CHECK(result.patches[0].virtual_size == 0 && result.patches[0].original_size == 0);
        auto patched = materialize(disk, result.patches[0]);
        write_file(root / "patched.rpf", patched);
        sandloader::ArchiveFile archive(root / "patched.rpf");
        auto child_toc = sandloader::read_toc(archive, 512);
        CHECK(child_toc.entries[1].offset() + 512 >= disk.size());
        CHECK(sandloader::read_binary(archive, child_toc, 1, 512) == grown);
        auto committed = sandloader::read_loose(result.patched_cache);
        CHECK(std::equal(committed.begin() + 512 + 32, committed.begin() + 512 + 48, patched.begin() + 512 + 32));
        CHECK(sandloader::read_loose(root / "rpf.cache") == cache);
        mods.overrides[0] = sandloader::classify(root / "grown.bin", "outer.rpf/child.rpf/new.bin");
        result = sandloader::build_patches(root, mods);
        CHECK(result.diagnostics.empty() && !result.patched_cache.empty());
        committed = sandloader::read_loose(result.patched_cache);
        CHECK(committed[512 + 4] == 3);
        CHECK(sandloader::read_loose(root / "rpf.cache") == cache);
        auto failed = sandloader::build_patches(root, mods, blocked_output);
        CHECK(failed.patched_cache.empty() && !failed.patches.empty());
        CHECK(failed.diagnostics.size() == 1 && failed.diagnostics[0].find("temporary file open") != std::string::npos);
        CHECK(sandloader::read_loose(blocked_output / "SandLoader/cache/rpf.cache") == first);
        CHECK(sandloader::read_loose(root / "rpf.cache") == cache);
        cache[0] = 'X';
        write_file(root / "rpf.cache", cache);
        result = sandloader::build_patches(root, mods);
        CHECK(result.patched_cache.empty() && !result.patches.empty());
        CHECK(result.diagnostics.size() == 1 && result.diagnostics[0].find("HSHR") != std::string::npos);
        CHECK(sandloader::read_loose(root / "rpf.cache") == cache);
        // A failed run must not publish the already-existing previous SandLoader/cache/rpf.cache.
        CHECK(sandloader::fs::exists(root / "SandLoader/cache/rpf.cache"));
        archive_group_conflict(root / "group-conflict");
        partial_cache(root / "partial");
        short_archive_signature(root / "short-signature");
        generated_xml_files(root / "generated-xml", local);
        patch_directory_paths(root, local);
        std::cout << "cache matching, available TOC room, integrity restamping and short-input rejection passed\n";
        std::cout
            << "Enhanced nested growth, cache TOC publication, nested additions and stock-file preservation passed\n";
        std::cout
            << "module cache directory, probe fallback and failed commit without stale-cache publication passed\n";
        std::cout << "patch directory candidates and in-patch-directory path matching passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
