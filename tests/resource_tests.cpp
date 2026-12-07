#include "fixtures.hpp"
#include "sandloader/package_state.hpp"
#include <iostream>
#include <cstring>
#include <random>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
void metadata_resources(const sandloader::fs::path& root) {
    write_test_crypto(root);
    auto resource = [](unsigned version, char marker) {
        sandloader::Bytes bytes(64, static_cast<std::uint8_t>(marker));
        const std::array<std::uint32_t, 4> header{0x37435352, version, 0x20000000, 0};
        std::memcpy(bytes.data(), header.data(), 16);
        return bytes;
    };
    for (auto extension : {".ymap", ".ytyp"}) {
        auto path = std::string("map") + extension;
        auto stock = resource(2, 'S'), lower = resource(2, 'L'), higher = resource(2, 'H');
        auto disk = fixture({{path, stock}, {"keep.bin", {'K'}}});
        write_file(root / "metadata.rpf", disk);
        {
            sandloader::ArchiveFile file(root / "metadata.rpf");
            auto toc = sandloader::read_toc(file, 0);
            auto& entry = toc.entries[*toc.find(path)];
            entry.kind = sandloader::EntryKind::resource;
            entry.stored = static_cast<std::uint32_t>(stock.size());
            entry.size = 0;
            entry.system_flags = 0x20000000;
            auto header = sandloader::encode_toc(toc);
            std::copy(header.begin(), header.end(), disk.begin());
        }
        auto outer = fixture({{"metadata.rpf", disk}});
        write_file(root / "outer.rpf", outer);
        sandloader::Bytes cache(8192);
        cache[0] = 'H';
        cache[1] = 'S';
        cache[2] = 'H';
        cache[3] = 'R';
        std::copy_n(outer.begin(), 512, cache.begin() + 64);
        std::copy_n(disk.begin(), 512, cache.begin() + 4096);
        write_file(root / "rpf.cache", cache);
        sandloader::Discovery discovery;
        for (auto id : {"Lower", "Higher"}) {
            sandloader::ModPackage package;
            package.id = id;
            discovery.packages.push_back(package);
        }
        auto add = [&](const char* id, int priority, const std::string& name, const sandloader::Bytes& bytes) {
            auto mod = sandloader::classify({}, "outer.rpf/metadata.rpf/" + name);
            mod.mod_id = id;
            mod.priority = priority;
            mod.generated = bytes;
            discovery.candidates.push_back(std::move(mod));
        };
        add("Lower", 10, path, lower);
        add("Higher", 20, path, higher);
        add("Higher", 20, "added" + std::string(extension), higher);
        auto crypto = sandloader::Crypto::load(root / "SandLoader.keys");
        for (unsigned state = 0; state < 3; ++state) {
            discovery.packages[1].enabled = state == 0;
            discovery.packages[0].enabled = state < 2;
            auto resolved = sandloader::resolve_package_state(discovery);
            auto patches = sandloader::build_patches(root, resolved, root / ("state-" + std::to_string(state)), true);
            for (const auto& diagnostic : patches.diagnostics)
                std::cerr << path << " state " << state << ": " << diagnostic << '\n';
            CHECK(patches.diagnostics.empty() && patches.failed_archives.empty());
            sandloader::PackageReader reader(root, resolved, patches, crypto);
            CHECK(reader.read("outer.rpf/metadata.rpf/keep.bin") == sandloader::Bytes{'K'});
            auto archive = reader.standalone_archive("outer.rpf/metadata.rpf");
            CHECK(archive);
            write_file(root / "exported.rpf", *archive);
            sandloader::ArchiveFile file(root / "exported.rpf");
            auto toc = sandloader::read_toc(file, 0);
            const auto& selected = toc.entries[*toc.find(path)];
            CHECK(selected.kind == sandloader::EntryKind::resource);
            CHECK(file.read(selected.offset(), static_cast<std::size_t>(selected.length())) == (state == 0   ? higher
                                                                                                : state == 1 ? lower
                                                                                                             : stock));
            if (state == 0) {
                auto& entry = toc.entries[*toc.find("added" + std::string(extension))];
                CHECK(entry.kind == sandloader::EntryKind::resource && entry.system_flags == 0x20000000 &&
                      entry.graphics_flags == 0);
                CHECK(file.read(entry.offset(), static_cast<std::size_t>(entry.length())) == higher);
            } else
                CHECK(!toc.find("added" + std::string(extension)));
        }
        sandloader::Discovery mods;
        auto invalid = sandloader::classify({}, "outer.rpf/metadata.rpf/" + path);
        invalid.generated = resource(99, 'X');
        sandloader::add_override(mods, std::move(invalid));
        auto rejected = sandloader::build_patches(root, mods, root / "invalid", true);
        CHECK(rejected.diagnostics.size() == 1 && rejected.diagnostics[0].find("conversion") != std::string::npos);
        mods = {};
        sandloader::ModPackage pso_package;
        pso_package.id = "Raw";
        mods.packages.push_back(pso_package);
        auto pso = sandloader::classify({}, "outer.rpf/metadata.rpf/raw" + std::string(extension));
        const sandloader::Bytes binary{'P', 'S', 'I', 'N', 'x'};
        pso.generated = binary;
        pso.mod_id = "Raw";
        mods.candidates.push_back(std::move(pso));
        mods = sandloader::resolve_package_state(mods);
        auto patches = sandloader::build_patches(root, mods, root / "pso", true);
        CHECK(patches.diagnostics.empty());
        sandloader::PackageReader reader(root, mods, patches, crypto);
        CHECK(reader.read("outer.rpf/metadata.rpf/raw" + std::string(extension)) == binary);
    }
}
void nested_source_precedence(const sandloader::fs::path& root, const sandloader::Bytes& resource) {
    auto child = fixture({{"test.ytd", resource},
                          {"grow.bin", sandloader::Bytes(8, 'O')},
                          {"empty.bin", {}},
                          {"fit.bin", sandloader::Bytes(256, 'O')}});
    write_file(root / "source-child.rpf", child);
    {
        sandloader::ArchiveFile file(root / "source-child.rpf");
        auto toc = sandloader::read_toc(file, 0);
        auto& entry = toc.entries[1];
        entry.kind = sandloader::EntryKind::resource;
        entry.stored = 0xffffff;
        entry.blocks = 0x1000;
        entry.graphics_flags = 0xd0000000;
        toc.entries[3].blocks = 0x1001;
        auto prefix = sandloader::encode_toc(toc);
        std::copy(prefix.begin(), prefix.end(), child.begin());
    }
    auto disk = fixture({{"child.rpf", child}});
    write_file(root / "source-outer.rpf", disk);
    sandloader::Discovery mods;
    auto replacement = sandloader::classify({}, "source-outer.rpf/child.rpf/test.ytd");
    replacement.generated = resource;
    sandloader::add_override(mods, std::move(replacement));
    sandloader::Bytes noise(600);
    std::mt19937 random(100);
    for (auto& byte : noise) byte = static_cast<std::uint8_t>(random());
    auto growth = sandloader::classify({}, "source-outer.rpf/child.rpf/grow.bin");
    growth.generated = noise;
    sandloader::add_override(mods, std::move(growth));
    auto result = sandloader::build_patches(root, mods);
    CHECK(result.diagnostics.empty() && result.patches.size() == 1);
    write_file(root / "source-rebuilt.rpf", materialize(disk, result.patches[0]));
    sandloader::ArchiveFile file(root / "source-rebuilt.rpf");
    auto outer = sandloader::read_toc(file, 0);
    auto base = outer.entries[1].offset();
    CHECK(base >= disk.size());
    auto nested = sandloader::read_toc(file, base);
    CHECK(nested.entries[1].stored == resource.size());
    CHECK(file.read(base + nested.entries[1].offset(), resource.size()) == resource);
    CHECK(sandloader::read_binary(file, nested, 2, base) == noise);
    CHECK(nested.entries[3].blocks == 0 && nested.entries[3].size == 0);
    CHECK(sandloader::read_loose(root / "source-outer.rpf") == disk);

    // Without the resource replacement, its unavailable source must fail the
    // rebuild and discard even a later fitting override of an ever-grown entry.
    mods.overrides.erase(mods.overrides.begin());
    auto fitting_growth = sandloader::classify({}, "source-outer.rpf/child.rpf/grow.bin");
    fitting_growth.generated = sandloader::Bytes(8, 'T');
    sandloader::add_override(mods, std::move(fitting_growth));
    auto fitting = sandloader::classify({}, "source-outer.rpf/child.rpf/fit.bin");
    fitting.generated = sandloader::Bytes(128, 'F');
    sandloader::add_override(mods, std::move(fitting));
    result = sandloader::build_patches(root, mods);
    CHECK(result.diagnostics.size() == 1 && result.diagnostics[0].find("nested rebuild") != std::string::npos);
    write_file(root / "source-fallback.rpf", materialize(disk, result.patches[0]));
    sandloader::ArchiveFile fallback(root / "source-fallback.rpf");
    outer = sandloader::read_toc(fallback, 0);
    CHECK(outer.entries[1].offset() == 512);
    nested = sandloader::read_toc(fallback, 512);
    CHECK(sandloader::read_binary(fallback, nested, 2, 512) == sandloader::Bytes(8, 'O'));
    CHECK(sandloader::read_binary(fallback, nested, 4, 512) == sandloader::Bytes(128, 'F'));
}
void addition_classification(const sandloader::fs::path& root) {
    write_test_crypto(root);
    auto disk = fixture({{"old.bin", {'O'}}});
    write_file(root / "outer.rpf", disk);
    for (auto extension : {".ytd", ".ydr", ".ydd", ".yft", ".ypt", ".ycd"}) {
        sandloader::Discovery mods;
        auto mod = sandloader::classify({}, std::string("outer.rpf/new") + extension);
        mod.generated = sandloader::Bytes{'B', 'A', 'D'};
        sandloader::add_override(mods, std::move(mod));
        auto result = sandloader::build_patches(root, mods);
        CHECK(result.diagnostics.size() == 1 && result.diagnostics[0].find("RSC7 header") != std::string::npos);
        CHECK(materialize(disk, result.patches[0]) == disk);
    }
    sandloader::Discovery mods;
    auto mod = sandloader::classify({}, "outer.rpf/new.bin");
    sandloader::Bytes payload{'R', 'S', 'C', '7'};
    mod.generated = payload;
    sandloader::add_override(mods, std::move(mod));
    auto result = sandloader::build_patches(root, mods);
    CHECK(result.diagnostics.empty());
    write_file(root / "added.rpf", materialize(disk, result.patches[0]));
    sandloader::ArchiveFile file(root / "added.rpf");
    auto toc = sandloader::read_toc(file, 0);
    auto index = toc.find("new.bin");
    CHECK(index && toc.entries[*index].kind == sandloader::EntryKind::binary);
    CHECK(sandloader::read_binary(file, toc, *index) == payload);
    CHECK(sandloader::read_loose(root / "outer.rpf") == disk);
}
void entry_encoding_isolation(const sandloader::fs::path& root) {
    for (bool enhanced : {false, true}) {
        auto directory = root / (enhanced ? "enhanced" : "legacy");
        write_test_crypto(directory);
        auto disk = fixture({{"untouched.bin", sandloader::Bytes(8, 'O')}, {"fit.bin", sandloader::Bytes(16, 'O')}});
        // An untouched resource offset is readable as metadata but outside our encoder's supported range.
        disk[37] = disk[38] = disk[39] = 255;
        write_file(directory / "outer.rpf", disk);
        sandloader::Bytes cache(512);
        cache[0] = 'H';
        cache[1] = 'S';
        cache[2] = 'H';
        cache[3] = 'R';
        cache[16] = 1;
        if (enhanced) {
            write_file(directory / "GTA5_Enhanced.exe", {});
            std::copy_n(disk.begin(), 80, cache.begin() + 64);
            write_file(directory / "rpf.cache", cache);
        }
        sandloader::Discovery mods;
        auto mod = sandloader::classify({}, "outer.rpf/fit.bin");
        mod.generated = sandloader::Bytes(64, 'N');
        sandloader::add_override(mods, std::move(mod));
        auto result = sandloader::build_patches(directory, mods);
        CHECK(result.diagnostics.empty() && result.patches.size() == 1);
        CHECK(result.patches[0].spans.size() == 2 && result.patches[0].spans[1].offset == 48);
        auto output = materialize(disk, result.patches[0]);
        CHECK(std::equal(disk.begin() + 32, disk.begin() + 48, output.begin() + 32));
        write_file(directory / "patched.rpf", output);
        sandloader::ArchiveFile file(directory / "patched.rpf");
        auto toc = sandloader::read_toc(file, 0);
        CHECK(sandloader::read_binary(file, toc, 2) == sandloader::Bytes(64, 'N'));
        if (enhanced) {
            auto committed = sandloader::read_loose(result.patched_cache);
            CHECK(std::equal(output.begin() + 48, output.begin() + 64, committed.begin() + 64 + 48));
            CHECK(sandloader::read_loose(directory / "rpf.cache") == cache);
        }
        CHECK(sandloader::read_loose(directory / "outer.rpf") == disk);
    }
}
int main(int argc, char** argv) {
    try {
        auto root = sandloader::fs::current_path() / "resource-fixtures";
        write_test_crypto(root);
        addition_classification(root / "addition-classification");
        entry_encoding_isolation(root / "entry-isolation");
        sandloader::Bytes resource(96, 'R');
        auto put = [&](unsigned offset, std::uint32_t value) { memcpy(resource.data() + offset, &value, 4); };
        put(0, 0x37435352);
        put(4, 13);
        put(8, 0);
        put(12, 0xd0000000);
        auto disk = fixture({{"test.ytd", resource}, {"handling.meta", {'O'}}});
        write_file(root / "outer.rpf", disk);
        {
            sandloader::ArchiveFile file(root / "outer.rpf");
            auto toc = sandloader::read_toc(file, 0);
            auto& entry = toc.entries[1];
            entry.kind = sandloader::EntryKind::resource;
            entry.stored = 96;
            entry.graphics_flags = 0xd0000000;
            auto bytes = sandloader::encode_toc(toc);
            std::copy(bytes.begin(), bytes.end(), disk.begin());
        }
        write_file(root / "outer.rpf", disk);
        resource.resize(160, 'N');
        write_file(root / "test.ytd", resource);
        sandloader::Discovery mods;
        sandloader::add_override(mods, sandloader::classify(root / "test.ytd", "outer.rpf/test.ytd"));
        auto result = sandloader::build_patches(root, mods);
        CHECK(result.diagnostics.empty() && result.patches.size() == 1);
        write_file(root / "patched.rpf", materialize(disk, result.patches[0]));
        sandloader::ArchiveFile file(root / "patched.rpf");
        auto toc = sandloader::read_toc(file, 0);
        CHECK(toc.entries[1].stored == 160 && toc.entries[1].graphics_flags == 0xd0000000);
        CHECK(toc.entries[1].offset() >= disk.size());
        CHECK(file.read(toc.entries[1].offset(), 160) == resource);
        nested_source_precedence(root, resource);
        metadata_resources(root / "metadata");
        put(4, 5);
        write_file(root / "wrong.ytd", resource);
        mods.overrides[0].disk_path = root / "wrong.ytd";
        result = sandloader::build_patches(root, mods);
        CHECK(result.diagnostics.size() == 1 && result.diagnostics[0].find("conversion") != std::string::npos);
        mods.overrides[0] = sandloader::classify(root / "test.ytd", "outer.rpf/new.ytd");
        result = sandloader::build_patches(root, mods);
        CHECK(result.diagnostics.empty());
        write_file(root / "added.rpf", materialize(disk, result.patches[0]));
        sandloader::ArchiveFile added(root / "added.rpf");
        auto added_toc = sandloader::read_toc(added, 0);
        auto entry = added_toc.find("new.ytd");
        CHECK(entry && added_toc.entries[*entry].kind == sandloader::EntryKind::resource);
        // Excluded merging means handling.meta is a normal whole-file binary replacement.
        write_file(root / "handling.meta", {'N', 'E', 'W'});
        mods.overrides[0] = sandloader::classify(root / "handling.meta", "outer.rpf/handling.meta");
        result = sandloader::build_patches(root, mods);
        CHECK(result.diagnostics.empty());
        write_file(root / "handling-result.rpf", materialize(disk, result.patches[0]));
        sandloader::ArchiveFile handling(root / "handling-result.rpf");
        auto handling_toc = sandloader::read_toc(handling, 0);
        CHECK(sandloader::read_binary(handling, handling_toc, 2) == sandloader::Bytes({'N', 'E', 'W'}));
        if (argc == 2) {
            auto sample = sandloader::fs::absolute(argv[1]);
            auto directory = sample.parent_path() / "roundtrip";
            auto bytes = sandloader::read_loose(sample);
            CHECK(bytes.size() >= 16);
            write_test_crypto(directory);
            auto disk = fixture({{"keep.bin", {'K'}}});
            write_file(directory / "map.rpf", disk);
            sandloader::Bytes cache(4096);
            cache[0] = 'H';
            cache[1] = 'S';
            cache[2] = 'H';
            cache[3] = 'R';
            std::copy_n(disk.begin(), 512, cache.begin() + 64);
            write_file(directory / "rpf.cache", cache);
            sandloader::Discovery mods;
            auto map = sandloader::classify(sample, "map.rpf/new.ymap");
            sandloader::add_override(mods, std::move(map));
            auto built = sandloader::build_patches(directory, mods, directory / "cache", true);
            CHECK(built.diagnostics.empty());
            auto crypto = sandloader::Crypto::load(directory / "SandLoader.keys");
            sandloader::PackageReader reader(directory, mods, built, crypto);
            auto archive = reader.standalone_archive("map.rpf");
            CHECK(archive);
            write_file(directory / "patched.rpf", *archive);
            sandloader::ArchiveFile file(directory / "patched.rpf");
            auto toc = sandloader::read_toc(file, 0);
            const auto& entry = toc.entries[*toc.find("new.ymap")];
            CHECK(entry.kind == sandloader::EntryKind::resource);
            CHECK(file.read(entry.offset(), static_cast<std::size_t>(entry.length())) == bytes);
            std::cout << "Real YMAP resource preserved in " << directory / "patched.rpf" << '\n';
        }
        std::cout << "opaque resources, YMAP/YTYP priority and additions, conversion rejection and whole-file "
                     "handling.meta passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
