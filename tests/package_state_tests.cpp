#include "fixtures.hpp"
#include "sandloader/package_state.hpp"
#include <iostream>
#include <random>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
void check_snapshot_payloads(const sandloader::fs::path& root, const std::string& name,
                             const sandloader::Bytes& original, const sandloader::Bytes& snapshot,
                             const sandloader::Crypto& crypto) {
    write_file(root / "snapshot-source.rpf", original);
    write_file(root / "snapshot-check.bin", snapshot);
    sandloader::ArchiveFile before(root / "snapshot-source.rpf"), after(root / "snapshot-check.bin");
    auto old = sandloader::read_toc(before, 0, &crypto, name, before.size()), next = sandloader::read_toc(after, 0);
    CHECK(next.encryption == sandloader::rpf_open && old.paths() == next.paths());
    for (std::size_t i = 0; i < old.entries.size(); ++i) {
        auto a = old.entries[i], b = next.entries[i];
        CHECK(a.kind == b.kind && a.system_flags == b.system_flags && a.graphics_flags == b.graphics_flags &&
              a.encrypted == b.encrypted);
        if (a.kind == sandloader::EntryKind::directory) continue;
        auto length = sandloader::stored_length(
            a, a.kind == sandloader::EntryKind::resource ? before.read(a.offset(), 16) : sandloader::Bytes{});
        CHECK(length == sandloader::stored_length(b, b.kind == sandloader::EntryKind::resource
                                                         ? after.read(b.offset(), 16)
                                                         : sandloader::Bytes{}));
        CHECK(before.read(a.offset(), static_cast<std::size_t>(length)) ==
              after.read(b.offset(), static_cast<std::size_t>(length)));
    }
}
void cached_additions(const sandloader::fs::path& root, bool nested, std::uint32_t encryption = sandloader::rpf_open) {
    write_test_crypto(root);
    if (encryption == sandloader::rpf_ng)
        for (auto name : {"ng-decrypt.bin", "ng-encrypt.bin"})
            sandloader::fs::copy_file(sandloader::fs::current_path() / "crypto-fixtures/SandLoader.keys" / name,
                                      root / "SandLoader.keys" / name);
    auto crypto = sandloader::Crypto::load(root / "SandLoader.keys");
    auto encrypt = [&](sandloader::Bytes bytes, const std::string& name) {
        write_file(root / "encoding.rpf", bytes);
        sandloader::ArchiveFile plain(root / "encoding.rpf");
        auto toc = sandloader::read_toc(plain, 0);
        toc.source_name = name;
        toc.encryption = encryption;
        auto header = sandloader::encode_toc(toc, &crypto);
        std::copy(header.begin(), header.end(), bytes.begin());
        return bytes;
    };
    sandloader::Bytes resource(37, 0x5b);
    auto child = fixture({{"keep.bin", {'K'}}, {"mesh.ydr", resource}});
    write_file(root / "resource.rpf", child);
    {
        sandloader::ArchiveFile plain(root / "resource.rpf");
        auto toc = sandloader::read_toc(plain, 0);
        auto& entry = toc.entries[*toc.find("mesh.ydr")];
        entry.kind = sandloader::EntryKind::resource;
        entry.stored = entry.size;
        entry.size = 0;
        entry.system_flags = 0x12345678;
        entry.graphics_flags = 0x98765432;
        auto header = sandloader::encode_toc(toc);
        std::copy(header.begin(), header.end(), child.begin());
    }
    if (nested) child = encrypt(std::move(child), "child.rpf");
    auto stock = nested ? fixture({{"child.rpf", child}, {"sibling.bin", {'S'}}}) : child;
    stock = encrypt(std::move(stock), "outer.rpf");
    std::string prefix = nested ? "outer.rpf/child.rpf/" : "outer.rpf/";
    write_file(root / "outer.rpf", stock);
    sandloader::Bytes cache(8192);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    std::copy_n(stock.begin(), 512, cache.begin() + 64);
    if (nested) std::copy_n(child.begin(), 512, cache.begin() + 4096);
    write_file(root / "rpf.cache", cache);
    write_file(root / "new.bin", {'N'});
    sandloader::Discovery source;
    sandloader::ModPackage mod;
    mod.id = "Added";
    source.packages.push_back(mod);
    for (unsigned i = 0; i < 24; ++i) {
        auto file =
            sandloader::classify(root / "new.bin", prefix + "new/path/added-long-file-" + std::to_string(i) + ".bin");
        file.mod_id = mod.id;
        source.candidates.push_back(std::move(file));
    }
    auto state = sandloader::resolve_package_state(source);
    auto built = sandloader::build_patches(root, state, root / "on", true);
    CHECK(built.failed_archives.empty() && built.diagnostics.empty() && !built.patched_cache.empty());
    sandloader::ArchiveFile physical(root / "outer.rpf", &built.patches.at(0));
    auto physical_toc = sandloader::read_toc(physical, 0, &crypto, "outer.rpf", physical.size());
    if (nested) {
        const auto entry = physical_toc.entries[*physical_toc.find("child.rpf")];
        physical_toc = sandloader::read_toc(physical, entry.offset(), &crypto, "child.rpf", entry.length());
    }
    CHECK(!physical_toc.find("new/path/added-long-file-0.bin"));
    sandloader::PackageReader reader(root, state, built, crypto);
    for (unsigned i = 0; i < 24; ++i)
        CHECK(reader.read(prefix + "new/path/added-long-file-" + std::to_string(i) + ".bin") == sandloader::Bytes{'N'});
    CHECK(reader.read(prefix + "keep.bin") == sandloader::Bytes{'K'});
    if (nested) CHECK(reader.read("outer.rpf/sibling.bin") == sandloader::Bytes{'S'});
    auto standalone = reader.standalone_archive("outer.rpf");
    CHECK(standalone);
    write_file(root / "standalone.rpf", *standalone);
    write_file(root / "cached-random-name.bin", *standalone);
    sandloader::ArchiveFile exported(root / "cached-random-name.bin");
    auto exported_toc = sandloader::read_toc(exported, 0);
    CHECK(exported_toc.encryption == sandloader::rpf_open);
    std::uint64_t base = 0;
    if (nested) {
        CHECK(sandloader::read_binary(exported, exported_toc, *exported_toc.find("sibling.bin")) ==
              sandloader::Bytes{'S'});
        const auto& entry = exported_toc.entries[*exported_toc.find("child.rpf")];
        base = entry.offset();
        exported_toc = sandloader::read_toc(exported, base);
        CHECK(exported_toc.encryption == sandloader::rpf_open);
    }
    CHECK(sandloader::read_binary(exported, exported_toc, *exported_toc.find("keep.bin"), base, &crypto) ==
          sandloader::Bytes{'K'});
    const auto& mesh = exported_toc.entries[*exported_toc.find("mesh.ydr")];
    CHECK(mesh.kind == sandloader::EntryKind::resource && mesh.system_flags == 0x12345678 &&
          mesh.graphics_flags == 0x98765432);
    CHECK(exported.read(base + mesh.offset(), static_cast<std::size_t>(mesh.length())) == resource);
    for (unsigned i = 0; i < 24; ++i) {
        auto index = exported_toc.find("new/path/added-long-file-" + std::to_string(i) + ".bin");
        CHECK(index);
        CHECK(sandloader::read_binary(exported, exported_toc, *index, base, &crypto) == sandloader::Bytes{'N'});
    }
    CHECK(reader.read_first(std::vector<std::string>{"outer.rpf"})->bytes == standalone);
    bool too_big = false;
    try {
        reader.standalone_archive("outer.rpf", 32);
    } catch (...) { too_big = true; }
    CHECK(too_big);
    source.packages[0].enabled = false;
    auto off = sandloader::resolve_package_state(source);
    auto off_built = sandloader::build_patches(root, off, root / "off", true);
    sandloader::PackageReader off_reader(root, off, off_built, crypto);
    CHECK(!off_reader.read(prefix + "new/path/added-long-file-0.bin"));
    CHECK(off_reader.read(prefix + "keep.bin") == sandloader::Bytes{'K'});
    CHECK(sandloader::read_loose(root / "rpf.cache") == cache);
}
int main(int argc, char** argv) {
    try {
        auto root =
            sandloader::fs::temp_directory_path() / ("sandloader-state-" + std::to_string(std::random_device{}()));
        for (auto encryption : {sandloader::rpf_open, sandloader::rpf_aes, sandloader::rpf_ng})
            for (bool nested : {false, true})
                cached_additions(root / (std::to_string(encryption) + (nested ? "-nested" : "-root")), nested,
                                 encryption);
        write_test_crypto(root);
        auto stock_child = fixture({{"weather.xml", {'S'}}, {"keep.bin", {'K'}}});
        auto stock = fixture({{"clouds.rpf", stock_child}, {"firefx.dat", {'F'}}});
        write_file(root / "outer.rpf", stock);
        write_file(root / "clouds.rpf", fixture({{"weather.xml", {'W'}}, {"keep.bin", {'K'}}}));
        write_file(root / "lower.xml", {'L'});
        write_file(root / "higher.xml", {'H'});
        sandloader::Discovery source;
        for (auto id : {"Lower", "VisualV"}) {
            sandloader::ModPackage mod;
            mod.id = id;
            source.packages.push_back(mod);
        }
        auto add = [&](const char* id, int priority, const char* disk, const char* path) {
            auto o = sandloader::classify(root / disk, path);
            o.mod_id = id;
            o.priority = priority;
            source.candidates.push_back(o);
        };
        add("Lower", 10, "lower.xml", "outer.rpf/clouds.rpf/weather.xml");
        add("VisualV", 20, "clouds.rpf", "outer.rpf/clouds.rpf");
        add("VisualV", 20, "higher.xml", "outer.rpf/firefx.dat");
        auto on = sandloader::resolve_package_state(source);
        CHECK(on.overrides.size() == 2 && on.redirects.empty());
        auto crypto = sandloader::Crypto::load(root / "SandLoader.keys");
        auto built = sandloader::build_patches(root, on, root / "on", false);
        CHECK(built.failed_archives.empty() && built.diagnostics.empty());
        sandloader::PackageReader on_reader(root, on, built, crypto);
        CHECK(on_reader.read("outer.rpf/clouds.rpf/weather.xml") == sandloader::Bytes{'W'});
        CHECK(on_reader.read("outer.rpf/firefx.dat") == sandloader::Bytes{'H'});
        CHECK(on_reader.read("outer.rpf/clouds.rpf") == sandloader::read_loose(root / "clouds.rpf"));
        CHECK(!on_reader.read("outer.rpf/not-there.xml"));
        auto off_source = source;
        off_source.packages[1].enabled = false;
        auto off = sandloader::resolve_package_state(off_source);
        CHECK(off.overrides.size() == 1 && off.overrides[0].mod_id == "Lower");
        auto off_built = sandloader::build_patches(root, off, root / "off", false);
        CHECK(off_built.diagnostics.empty());
        sandloader::PackageReader off_reader(root, off, off_built, crypto);
        CHECK(off_reader.read("outer.rpf/clouds.rpf/weather.xml") == sandloader::Bytes{'L'});
        CHECK(off_reader.read("outer.rpf/clouds.rpf/keep.bin") == sandloader::Bytes{'K'});
        CHECK(off_reader.read("outer.rpf/firefx.dat") == sandloader::Bytes{'F'});
        std::vector<std::string> mounts{"missing.rpf/weather.xml", "outer.rpf/clouds.rpf/weather.xml",
                                        "outer.rpf/weather.xml"};
        auto mounted = off_reader.read_first(mounts);
        CHECK(mounted && mounted->archive_path == "outer.rpf/clouds.rpf/weather.xml" &&
              mounted->bytes == sandloader::Bytes{'L'});
        CHECK(!off_reader.read_first(std::vector<std::string>{"outer.rpf/missing.xml"}));
        CHECK(
            off_reader.read_first(std::vector<std::string>{"missing.rpf/firefx.dat", "outer.rpf/firefx.dat"})->bytes ==
            sandloader::Bytes{'F'});
        write_file(root / "empty.rpf", fixture({{"weather.xml", {}}}));
        mounts.insert(mounts.begin(), "empty.rpf/weather.xml");
        mounted = off_reader.read_first(mounts);
        CHECK(mounted && mounted->archive_path == "empty.rpf/weather.xml" && mounted->bytes.empty());
        write_file(root / "bad.rpf", {'B', 'A', 'D'});
        mounts.insert(mounts.begin(), "bad.rpf/weather.xml");
        bool bad_mount = false;
        try {
            off_reader.read_first(mounts);
        } catch (...) { bad_mount = true; }
        CHECK(bad_mount);  // Corruption in the winning mount must not silently select an older file.
        CHECK(on_reader.read("outer.rpf/clouds.rpf/weather.xml") ==
              sandloader::Bytes{'W'});  // Old generation remains usable.
        for (auto bad : {"../outer.rpf/firefx.dat", "C:/outer.rpf/firefx.dat", "/outer.rpf/firefx.dat"}) {
            bool rejected = false;
            try {
                on_reader.read(bad);
            } catch (...) { rejected = true; }
            CHECK(rejected);
        }
        bool rejected = false;
        try {
            on_reader.read("outer.rpf/clouds.rpf", 1);
        } catch (...) { rejected = true; }
        CHECK(rejected);
        CHECK(sandloader::read_loose(root / "outer.rpf") == stock);
        if (argc > 1) {
            auto game = sandloader::fs::path(argv[1]);
            auto installed = sandloader::discover(game / "SandLoader/mods");
            auto mod = std::find_if(installed.packages.begin(), installed.packages.end(),
                                    [](const auto& p) { return p.id == "VisualV"; });
            CHECK(mod != installed.packages.end());
            std::vector<std::string> paths;
            for (const auto& file : installed.candidates)
                if (file.mod_id == mod->id) paths.push_back(file.relative_path);
            auto keys = sandloader::Crypto::load(game / "SandLoader.keys");
            for (bool enabled : {true, false}) {
                mod->enabled = enabled;
                auto state = sandloader::resolve_package_state(installed);
                auto result =
                    sandloader::build_patches(game, state, root / (enabled ? "installed-on" : "installed-off"), true);
                CHECK(result.failed_archives.empty() && result.diagnostics.empty());
                sandloader::PackageReader reader(game, state, result, keys);
                std::size_t existing = 0, missing = 0, fallbacks = 0;
                for (const auto& path : paths) {
                    auto save_settings = [&](const sandloader::Bytes& contents) {
                        if (path.find("/timecycle/timecycle_mods_") != std::string::npos && path.ends_with(".xml"))
                            write_file(root / (enabled ? "installed-on" : "installed-off") / "modifier-files" /
                                           sandloader::fs::path(path).filename(),
                                       contents);
                        if (path.ends_with("/weather.xml") || path.ends_with("/blizzard_emitter_mist.xml") ||
                            path.ends_with("/blizzard_render_mist.xml"))
                            write_file(root / (enabled ? "installed-on" : "installed-off") / "weather-files" /
                                           sandloader::fs::path(path).filename(),
                                       contents);
                        if (path.ends_with("/clouds.xml") || path.ends_with("/cloudkeyframes.xml"))
                            write_file(root / (enabled ? "installed-on" : "installed-off") / "cloud-files" /
                                           sandloader::fs::path(path).filename(),
                                       contents);
                    };
                    auto bytes = reader.read(path);
                    if (bytes) {
                        ++existing;
                        save_settings(*bytes);
                    } else {
                        ++missing;
                        std::vector<std::string> matches;
                        auto search = [&](const std::string& candidate) {
                            if (auto raw = reader.read(candidate)) {
                                matches.push_back(candidate);
                                save_settings(*raw);
                                if (candidate.ends_with(".rpf")) {
                                    auto archive = reader.standalone_archive(candidate);
                                    CHECK(archive);
                                    check_snapshot_payloads(root, sandloader::fs::path(path).filename().string(), *raw,
                                                            *archive, keys);
                                    write_file(root / "installed-off" / "cloud-files" /
                                                   sandloader::fs::path(path).filename(),
                                               *archive);
                                    std::cout << "Standalone stock archive verified: " << candidate << '\n';
                                }
                            }
                        };
                        if (path.starts_with("update/update.rpf/common/"))
                            search("common.rpf/" + path.substr(std::string_view("update/update.rpf/common/").size()));
                        else if (path.starts_with("update/update.rpf/x64/"))
                            for (char letter = 'a'; letter <= 'w'; ++letter)
                                search(std::string("x64") + letter + ".rpf/" +
                                       path.substr(std::string_view("update/update.rpf/x64/").size()));
                        CHECK(!matches.empty());
                        ++fallbacks;
                        for (const auto& match : matches) std::cout << "Lower archive candidate: " << match << '\n';
                    }
                    if (enabled) {
                        auto source_file =
                            std::find_if(installed.candidates.begin(), installed.candidates.end(), [&](const auto& o) {
                                return o.mod_id == "VisualV" && o.relative_path == path;
                            });
                        CHECK(bytes == sandloader::read_loose(source_file->disk_path));
                        if (path.ends_with(".rpf")) {
                            auto archive = reader.standalone_archive(path);
                            CHECK(archive);
                            check_snapshot_payloads(root, sandloader::fs::path(path).filename().string(), *bytes,
                                                    *archive, keys);
                            write_file(root / "installed-on" / "cloud-files" / sandloader::fs::path(path).filename(),
                                       *archive);
                            std::cout << "Standalone mod archive verified: " << path << '\n';
                        }
                    }
                }
                std::cout << "VisualV generation enabled=" << enabled << " files=" << paths.size()
                          << " resolved=" << existing << " absent=" << missing << " lower_archive_matches=" << fallbacks
                          << '\n';
            }
        }
        std::cout << "Package-state winner and nested generation reader tests passed\nFixture directory: "
                  << sandloader::trace_path(root) << '\n';
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
