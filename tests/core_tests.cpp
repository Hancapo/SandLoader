#include "sandloader/loader.hpp"
#include "sandloader/rpf.hpp"
#include <iostream>
#include <stdexcept>
#include <random>

#include "fixtures.hpp"

#define CHECK(expression)                                                                                              \
    do {                                                                                                               \
        if (!(expression)) throw std::runtime_error(#expression);                                                      \
    } while (false)
void physical_tail_replacements(const sandloader::fs::path& root) {
    for (bool enhanced : {false, true})
        for (unsigned replacement_size : {300u, 600u}) {
            auto directory = root / (enhanced ? "enhanced" : "legacy") / std::to_string(replacement_size);
            write_test_crypto(directory);
            auto disk = fixture({{"good.bin", sandloader::Bytes(8, 'O')}, {"tail.bin", sandloader::Bytes(256, 'T')}});
            disk.resize(1280);
            write_file(directory / "outer.rpf", disk);
            sandloader::Bytes cache(1024);
            cache[0] = 'H';
            cache[1] = 'S';
            cache[2] = 'H';
            cache[3] = 'R';
            cache[16] = 1;
            if (enhanced) {
                write_file(directory / "GTA5_Enhanced.exe", {});
                std::copy_n(disk.begin(), 512, cache.begin() + 64);
                write_file(directory / "rpf.cache", cache);
            }
            sandloader::Bytes replacement(replacement_size);
            std::mt19937 random(178);
            for (auto& byte : replacement) byte = static_cast<std::uint8_t>(random());
            auto compressed = sandloader::deflate_raw(replacement);
            CHECK(compressed.size() > 256 && (compressed.size() > 512) == (replacement_size == 600));
            sandloader::Discovery mods;
            auto tail = sandloader::classify({}, "outer.rpf/tail.bin");
            tail.generated = replacement;
            sandloader::add_override(mods, std::move(tail));
            auto good = sandloader::classify({}, "outer.rpf/good.bin");
            good.generated = sandloader::Bytes(128, 'G');
            sandloader::add_override(mods, std::move(good));
            auto result = sandloader::build_patches(directory, mods);
            CHECK(result.patches.size() == 1);
            if (replacement_size == 300) {
                CHECK(result.diagnostics.size() == 1 &&
                      result.diagnostics[0].find("in-place payload outside file") != std::string::npos);
                CHECK(result.patches[0].virtual_size == 0);
            } else
                CHECK(result.diagnostics.empty());
            write_file(directory / "patched.rpf", materialize(disk, result.patches[0]));
            sandloader::ArchiveFile file(directory / "patched.rpf");
            auto toc = sandloader::read_toc(file, 0);
            CHECK(sandloader::read_binary(file, toc, 1) == sandloader::Bytes(128, 'G'));
            if (replacement_size == 300) {
                CHECK(toc.entries[2].offset() == 1024 && file.size() == disk.size());
                CHECK(sandloader::read_binary(file, toc, 2) == sandloader::Bytes(256, 'T'));
            } else {
                CHECK(toc.entries[2].offset() == 1536);
                CHECK(sandloader::read_binary(file, toc, 2) == replacement);
            }
            CHECK(sandloader::read_loose(directory / "outer.rpf") == disk);
            if (enhanced)
                CHECK(!result.patched_cache.empty() && sandloader::read_loose(directory / "rpf.cache") == cache);
        }
}
void discovery_boundaries(const sandloader::fs::path& root) {
    struct Case {
        const char* disk;
        const char* archive;
        const char* inner;
    };
    const Case cases[]{{"UPDATE--update.rpf/file.bin", "update/update.rpf", "file.bin"},
                       {"update----update.rpf/file.bin", "update----update.rpf", "file.bin"},
                       {"--update.rpf/file.bin", "--update.rpf", "file.bin"},
                       {"update.rpf--/file.bin", "", "update.rpf--/file.bin"},
                       {"root/update--update.rpf/file.bin", "root/update--update.rpf", "file.bin"},
                       {"fake.rpfdir/outer.rpf/file.bin", "fake.rpfdir/outer.rpf", "file.bin"},
                       {"file.rpf.bak", "", "file.rpf.bak"},
                       {"outer.rpf/file.rpf.txt", "outer.rpf", "file.rpf.txt"}};
    for (const auto& item : cases) write_file(root / item.disk, {'X'});
    auto discovery = sandloader::discover(root);
    CHECK(discovery.diagnostics.empty() && discovery.overrides.size() == std::size(cases));
    for (const auto& item : cases) {
        auto found = std::find_if(discovery.overrides.begin(), discovery.overrides.end(),
                                  [&](const auto& value) { return value.disk_path == root / item.disk; });
        CHECK(found != discovery.overrides.end());
        CHECK(found->archive_path == item.archive && found->inner_path == item.inner);
    }
    CHECK(sandloader::archive_segments("fake.rpfdir/outer.rpf") ==
          std::vector<std::string>({"fake.rpf", "dir/outer.rpf"}));
    CHECK(sandloader::watched_for(discovery, "c:/fixture/fake.rpf") == "fake.rpf");
    CHECK(!sandloader::watched_for(discovery, "c:/fixture/file.rpf.bak"));
}
void generation_selection(const sandloader::fs::path& root) {
    auto empty = root / "empty", cache_root = root / "cache", probe = root / "probe",
         directories = root / "directories";
    sandloader::fs::create_directories(empty);
    write_file(cache_root / "rpf.cache", {});
    write_file(probe / "GTA5_Enhanced.exe", {});
    sandloader::fs::create_directories(directories / "rpf.cache");
    sandloader::fs::create_directories(directories / "GTA5_Enhanced.exe");
    for (auto path : {empty, cache_root, probe, directories})
        CHECK(sandloader::detect_enhanced(path, "prefix-EnHaNcEd-suffix.exe"));
    CHECK(!sandloader::detect_enhanced(empty, "launcher.exe"));
    CHECK(!sandloader::detect_enhanced(empty, "GTA5.exe"));
    CHECK(sandloader::detect_enhanced(cache_root, "GTA5.exe"));
    CHECK(sandloader::detect_enhanced(cache_root));
    CHECK(!sandloader::detect_enhanced(probe, "GTA5.EXE"));
    CHECK(sandloader::detect_enhanced(probe, "launcher.exe"));
    CHECK(!sandloader::detect_enhanced(directories, "launcher.exe"));
    write_test_crypto(cache_root);
    auto disk = fixture({{"file.bin", sandloader::Bytes(8, 'O')}});
    write_file(cache_root / "outer.rpf", disk);
    sandloader::Bytes cache(512);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    cache[16] = 1;
    std::copy_n(disk.begin(), 80, cache.begin() + 64);
    write_file(cache_root / "rpf.cache", cache);
    sandloader::Bytes grown(1536);
    std::mt19937 random(1536);
    for (auto& byte : grown) byte = static_cast<std::uint8_t>(random());
    sandloader::Discovery mods;
    auto mod = sandloader::classify({}, "outer.rpf/file.bin");
    mod.generated = grown;
    sandloader::add_override(mods, std::move(mod));
    for (auto mode : {std::optional<bool>{}, std::optional<bool>{true}, std::optional<bool>{false}}) {
        auto result = sandloader::build_patches(cache_root, mods, {}, mode);
        CHECK(result.diagnostics.empty() && result.patches.size() == 1);
        CHECK((result.patches[0].virtual_size == 0) == mode.value_or(true));
        CHECK(result.patched_cache.empty() == !mode.value_or(true));
    }
    CHECK(sandloader::read_loose(cache_root / "rpf.cache") == cache &&
          sandloader::read_loose(cache_root / "outer.rpf") == disk);
}
void redirect_conflicts() {
    struct Checkpoint {
        unsigned count, buckets;
        std::uint64_t order_hash;
    };
    const Checkpoint checkpoints[] = {
        {2, 8, 0xc55a4c9238f5633d},      {8, 8, 0xdb2bf76d40c85224},       {9, 64, 0x28dca1e2a2e8f91d},
        {64, 64, 0xe61344ac6dae38ee},    {65, 512, 0x8469826ec0c75b15},    {512, 512, 0xb5e3f972d1a338ce},
        {513, 1024, 0x48eee4a0f9324c21}, {1024, 1024, 0x9f22dbe1205d0e29}, {1025, 2048, 0x555003cadbf5f7ab}};
    sandloader::Discovery redirects;
    sandloader::add_override(redirects, sandloader::classify("short", "b.rpf"));
    sandloader::add_override(redirects, sandloader::classify("long", "a24.rpf/b.rpf"));
    // Colliding buckets reverse during rehash.
    for (unsigned count = 2; count <= 1025; ++count) {
        if (count > 2) {
            auto name = "filler" + std::to_string(count) + ".rpf";
            sandloader::add_override(redirects, sandloader::classify(name, name));
        }
        CHECK(*sandloader::redirect_for(redirects, "c:/gta/a24.rpf/b.rpf") ==
              (count >= 9 && count <= 64 ? "short" : "long"));
        for (const auto& checkpoint : checkpoints)
            if (checkpoint.count == count) {
                CHECK(redirects.redirects.bucket_count() == checkpoint.buckets);
                std::string order;
                for (const auto& [suffix, destination] : redirects.redirects) {
                    if (!order.empty()) order += '\n';
                    order += suffix;
                }
                CHECK(std::hash<std::string>{}(order) == checkpoint.order_hash);
            }
        if (count == 8) {
            sandloader::add_override(redirects, sandloader::classify("updated", "B.RPF"));
            CHECK(redirects.redirects.size() == 8);
            CHECK(*sandloader::redirect_for(redirects, "c:/gta/b.rpf") == "updated");
            CHECK(*sandloader::redirect_for(redirects, "c:/gta/a24.rpf/b.rpf") == "long");
            sandloader::add_override(redirects, sandloader::classify("short", "b.rpf"));
        }
    }
    CHECK(!sandloader::redirect_for(redirects, "c:/game/a24.rpf/b.rpf"));
    CHECK(!sandloader::redirect_for(redirects, "c:/gta/a24.rpf/b.rpf", true));
    CHECK(*sandloader::redirect_for(redirects, "c:/gta/prefixb.rpf") == "short");
    sandloader::Discovery different_buckets;
    sandloader::add_override(different_buckets, sandloader::classify("short", "b.rpf"));
    sandloader::add_override(different_buckets, sandloader::classify("long", "outer.rpf/a.rpf/b.rpf"));
    CHECK(*sandloader::redirect_for(different_buckets, "c:/gta/outer.rpf/a.rpf/b.rpf") == "short");
    sandloader::Discovery dlc;
    sandloader::add_override(dlc, sandloader::classify("first", "update/x64/dlcpacks/car/dlc.rpf"));
    sandloader::add_override(dlc, sandloader::classify("second", "update/x64/dlcpacks/car/dlc.rpf"));
    CHECK(dlc.redirects.size() == 1 && dlc.dlc_packs == std::vector<std::string>({"car", "car"}));
    CHECK(*sandloader::redirect_for(dlc, "c:/gta/update/x64/dlcpacks/car/dlc.rpf") == "second");
    std::cout << "whole-RPF suffix conflicts, exact duplicates and four rehash transitions passed\n";
}
void deferred_conflicts(const sandloader::fs::path& root) {
    std::vector<std::pair<std::string, sandloader::Bytes>> files;
    for (unsigned i = 1; i <= 9; ++i)
        files.push_back({"file" + std::to_string(i) + ".bin", sandloader::Bytes(256, 'O')});
    auto child = fixture(files);
    write_file(root / "deferred-child.rpf", child);
    sandloader::Toc toc;
    {
        sandloader::ArchiveFile file(root / "deferred-child.rpf");
        toc = sandloader::read_toc(file, 0);
    }
    auto separate_blocks = toc.entries[9].blocks;
    toc.entries[9].blocks = toc.entries[1].blocks;
    auto prefix = sandloader::encode_toc(toc);
    std::copy(prefix.begin(), prefix.end(), child.begin());
    auto disk = fixture({{"child.rpf", child}});
    write_file(root / "deferred.rpf", disk);
    sandloader::Discovery mods;
    auto add = [&](unsigned index, char byte) {
        auto mod = sandloader::classify({}, "deferred.rpf/child.rpf/file" + std::to_string(index) + ".bin");
        mod.generated = sandloader::Bytes(256, byte);
        sandloader::add_override(mods, std::move(mod));
    };
    add(1, 'X');
    add(9, 'Y');
    add(9, 'Z');
    auto result = sandloader::build_patches(root, mods);
    CHECK(result.diagnostics.empty() && result.patches.size() == 1);
    CHECK(result.patches[0].spans[0].bytes == sandloader::deflate_raw(sandloader::Bytes(256, 'Z')));
    CHECK(result.patches[0].spans[1].bytes == sandloader::deflate_raw(sandloader::Bytes(256, 'X')));
    write_file(root / "deferred-result.rpf", materialize(disk, result.patches[0]));
    {
        sandloader::ArchiveFile file(root / "deferred-result.rpf");
        auto nested = sandloader::read_toc(file, 512);
        CHECK(sandloader::read_binary(file, nested, 1, 512) == sandloader::Bytes(256, 'X'));
        CHECK(sandloader::read_binary(file, nested, 9, 512) == sandloader::Bytes(256, 'X'));
    }
    for (unsigned i = 2; i <= 8; ++i) add(i, static_cast<char>('A' + i));
    result = sandloader::build_patches(root, mods);
    CHECK(result.diagnostics.empty());
    CHECK(result.patches[0].spans[0].bytes == sandloader::deflate_raw(sandloader::Bytes(256, 'Z')));
    CHECK(result.patches[0].spans[1].bytes == sandloader::deflate_raw(sandloader::Bytes(256, 'X')));

    toc.entries[9].blocks = separate_blocks;
    prefix = sandloader::encode_toc(toc);
    std::copy(prefix.begin(), prefix.end(), child.begin());
    disk = fixture({{"child.rpf", child}});
    write_file(root / "deferred.rpf", disk);
    result = sandloader::build_patches(root, mods);
    CHECK(result.diagnostics.empty());
    write_file(root / "deferred-disjoint.rpf", materialize(disk, result.patches[0]));

    // Declared nested data extends beyond the physical outer file; a skipped
    // deferred payload must not leave its new compressed metadata selected.
    toc.entries[1].blocks = static_cast<std::uint32_t>(disk.size() / 512);
    prefix = sandloader::encode_toc(toc);
    std::copy(prefix.begin(), prefix.end(), child.begin());
    disk = fixture({{"child.rpf", child}});
    write_file(root / "deferred.rpf", disk);
    mods.overrides.resize(1);
    result = sandloader::build_patches(root, mods);
    CHECK(result.diagnostics.size() == 1 &&
          result.diagnostics[0].find("deferred payload outside file") != std::string::npos);
    CHECK(materialize(disk, result.patches[0]) == disk);
    std::cout
        << "deferred nested collisions, duplicate payloads, rehash and rejected-payload metadata rollback passed\n";
}
void addition_header_limits(const sandloader::fs::path& root) {
    for (bool has_offset : {true, false}) {
        auto path = root / (has_offset ? "empty-offset.rpf" : "no-offset.rpf");
        auto disk = fixture({{"empty.bin", {}}});
        if (!has_offset) disk[37] = 0;  // Binary entry sector offset, with zero payload length.
        disk.resize(2048);
        write_file(path, disk);
        auto name = has_offset ? std::string(450, 'n') : "new.bin";
        sandloader::Discovery mods;
        auto mod = sandloader::classify({}, path.filename().string() + "/" + name);
        mod.generated = sandloader::Bytes{'N'};
        sandloader::add_override(mods, std::move(mod));
        auto result = sandloader::build_patches(root, mods);
        CHECK(result.patches.size() == 1 && result.diagnostics.size() == 1);
        CHECK(result.diagnostics[0].find("additions exceed TOC room") != std::string::npos);
        const auto& patch = result.patches[0];
        CHECK(patch.spans.size() == 1 && patch.spans[0].offset == 2048 && patch.virtual_size == 2560);
        CHECK(patch.spans[0].bytes == sandloader::Bytes{'N'});
        auto output = materialize(disk, patch);
        CHECK(std::equal(disk.begin(), disk.end(), output.begin()));
        CHECK(sandloader::read_loose(path) == disk);
    }
}
void binary_additions(const sandloader::fs::path& root) {
    auto disk = fixture({{"old.bin", {'O'}}});
    write_file(root / "raw-additions.rpf", disk);
    for (auto size : {0u, 1536u, 0x1000000u}) {
        sandloader::Discovery mods;
        auto mod = sandloader::classify({}, "raw-additions.rpf/new.bin");
        mod.generated = sandloader::Bytes(size, 'N');
        sandloader::add_override(mods, std::move(mod));
        auto result = sandloader::build_patches(root, mods);
        CHECK(result.diagnostics.empty() && result.patches.size() == 1);
        const auto& patch = result.patches[0];
        CHECK(patch.spans[0].offset == disk.size() && patch.spans[0].bytes == sandloader::Bytes(size, 'N'));
        CHECK(patch.virtual_size == (size ? disk.size() + size : 0));
        write_file(root / "raw-added.rpf", materialize(disk, patch));
        sandloader::ArchiveFile file(root / "raw-added.rpf");
        auto toc = sandloader::read_toc(file, 0);
        auto index = toc.find("new.bin");
        CHECK(index);
        const auto& entry = toc.entries[*index];
        CHECK(entry.kind == sandloader::EntryKind::binary && entry.stored == 0 && entry.encrypted == 0);
        CHECK(entry.size == size && entry.offset() == disk.size());
        CHECK(sandloader::read_binary(file, toc, *index) == sandloader::Bytes(size, 'N'));
        CHECK(sandloader::read_loose(root / "raw-additions.rpf") == disk);
    }
}
void detailed_trace(const sandloader::fs::path& root) {
    SetLastError(ERROR_ACCESS_DENIED);
    CHECK(sandloader::trace_path(sandloader::fs::path(L"caf\u00e9")) == "caf\xc3\xa9");
    CHECK(GetLastError() == ERROR_ACCESS_DENIED);
    auto disk = fixture({{"file.bin", {'O'}}});
    write_file(root / "trace.rpf", disk);
    sandloader::Discovery mods;
    auto mod = sandloader::classify({}, "trace.rpf/file.bin");
    mod.generated = sandloader::Bytes(32, 'N');
    sandloader::add_override(mods, std::move(mod));
    std::string events;
    sandloader::Trace trace([&](std::string_view line) {
        events += line;
        events += '\n';
    });
    auto traced = sandloader::build_patches(root, mods, {}, false, trace);
    CHECK(traced.diagnostics.empty());
    for (auto text :
         {"BUILD begin", "CRYPTO explicit material=aes.bin", "CRYPTO ready", "ARCHIVE opened path=trace.rpf",
          "OVERRIDE prepared", "OVERRIDE in-place", "OVERRIDE metadata", "SPAN archive=trace.rpf", "BUILD done"})
        CHECK(events.find(text) != std::string::npos);
    sandloader::Trace broken([](std::string_view) {
        SetLastError(ERROR_DISK_FULL);
        throw std::runtime_error("log sink failed");
    });
    SetLastError(ERROR_ACCESS_DENIED);
    broken("test {}", 1);
    CHECK(GetLastError() == ERROR_ACCESS_DENIED);
    auto unlogged = sandloader::build_patches(root, mods, {}, false, broken);
    CHECK(unlogged.diagnostics == traced.diagnostics);
    CHECK(materialize(disk, unlogged.patches[0]) == materialize(disk, traced.patches[0]));
}
void stored_entry_names(const sandloader::fs::path& root) {
    auto disk = fixture(
        {{"/file.bin", {'A'}}, {"file.bin", {'B'}}, {"\\other.bin", {'C'}}, {"other.bin", {'D'}}, {"Z.BIN", {'Z'}}});
    write_file(root / "entry-names.rpf", disk);
    {
        sandloader::ArchiveFile file(root / "entry-names.rpf");
        auto toc = sandloader::read_toc(file, 0);
        CHECK(toc.find("file.bin") == 2 && toc.find("other.bin") == 4 && toc.find("z.bin") == 5);
    }
    sandloader::Discovery mods;
    for (auto path : {"file.bin", "0.bin"}) {
        auto mod = sandloader::classify({}, std::string("entry-names.rpf/") + path);
        mod.generated = sandloader::Bytes{'N'};
        sandloader::add_override(mods, std::move(mod));
    }
    auto result = sandloader::build_patches(root, mods);
    CHECK(result.diagnostics.empty() && result.patches.size() == 1);
    write_file(root / "entry-names-result.rpf", materialize(disk, result.patches[0]));
    sandloader::ArchiveFile file(root / "entry-names-result.rpf");
    auto toc = sandloader::read_toc(file, 0);
    CHECK(toc.name(1) == "/file.bin" && toc.name(2) == "0.bin" && toc.name(3) == "file.bin");
    CHECK(toc.find("file.bin") == 3 && toc.find("other.bin") == 5 && toc.find("z.bin") == 6);
    CHECK(sandloader::read_binary(file, toc, 1) == sandloader::Bytes{'A'});
    CHECK(sandloader::read_binary(file, toc, 2) == sandloader::Bytes{'N'} &&
          sandloader::read_binary(file, toc, 3) == sandloader::Bytes{'N'});
    CHECK(sandloader::read_binary(file, toc, 4) == sandloader::Bytes{'C'});
    CHECK(sandloader::read_loose(root / "entry-names.rpf") == disk);
}
void directory_additions(const sandloader::fs::path& root) {
    sandloader::Toc toc;
    toc.names = {0};
    auto named = [&](std::string_view name) {
        sandloader::Entry entry;
        entry.name = static_cast<std::uint32_t>(toc.names.size());
        toc.names.insert(toc.names.end(), name.begin(), name.end());
        toc.names.push_back(0);
        return entry;
    };
    auto directory = [&](std::string_view name, unsigned first, unsigned count) {
        auto entry = named(name);
        entry.kind = sandloader::EntryKind::directory;
        entry.first = first;
        entry.count = count;
        return entry;
    };
    toc.entries = {directory("", 1, 3), directory("alpha", 4, 1), directory("beta", 5, 1), directory("empty", 6, 0)};
    auto a = named("a.bin");
    a.blocks = 1;
    a.size = 1;
    toc.entries.push_back(a);
    auto z = named("z.bin");
    z.blocks = 2;
    z.size = 1;
    toc.entries.push_back(z);
    toc.names.resize((toc.names.size() + 15) & ~std::size_t(15));
    auto disk = sandloader::encode_toc(toc);
    disk.resize(1536);
    disk[512] = 'A';
    disk[1024] = 'Z';
    write_file(root / "directories.rpf", disk);
    sandloader::Discovery mods;
    for (auto [path, byte] :
         {std::pair{"aardvark.bin", 'R'}, {"alpha/b.bin", 'B'}, {"empty/new.bin", 'E'}, {"omega.bin", 'W'}}) {
        auto mod = sandloader::classify({}, std::string("directories.rpf/") + path);
        mod.generated = sandloader::Bytes{static_cast<std::uint8_t>(byte)};
        sandloader::add_override(mods, std::move(mod));
    }
    auto result = sandloader::build_patches(root, mods);
    CHECK(result.diagnostics.empty());
    write_file(root / "directory-additions-unaligned.rpf", materialize(disk, result.patches[0]));
    sandloader::ArchiveFile file(root / "directory-additions-unaligned.rpf");
    auto added = sandloader::read_toc(file, 0);
    CHECK(added.entries[0].count == 5 && added.entries.size() == 10);
    CHECK(added.names.size() % 16 != 0);
    for (auto [path, byte] : {std::pair{"aardvark.bin", 'R'},
                              {"alpha/a.bin", 'A'},
                              {"alpha/b.bin", 'B'},
                              {"beta/z.bin", 'Z'},
                              {"empty/new.bin", 'E'},
                              {"omega.bin", 'W'}}) {
        auto index = added.find(path);
        CHECK(index);
        CHECK(sandloader::read_binary(file, added, *index) == sandloader::Bytes{static_cast<std::uint8_t>(byte)});
    }
    auto aligned_mod = sandloader::classify({}, "directories.rpf/pad000.bin");
    aligned_mod.generated = sandloader::Bytes{'P'};
    sandloader::add_override(mods, std::move(aligned_mod));
    result = sandloader::build_patches(root, mods);
    CHECK(result.diagnostics.empty());
    write_file(root / "directory-additions.rpf", materialize(disk, result.patches[0]));
    sandloader::ArchiveFile aligned_file(root / "directory-additions.rpf");
    CHECK(sandloader::read_toc(aligned_file, 0).names.size() % 16 == 0);
    // A zero-start empty directory lets the first insertion displace the root,
    // reproducing an original edge case. The second addition must reject that parent.
    toc.entries = {directory("", 1, 1), directory("empty", 0, 0)};
    toc.names.resize((toc.names.size() + 15) & ~std::size_t(15));
    disk = sandloader::encode_toc(toc);
    disk.resize(512);
    write_file(root / "parent-edge.rpf", disk);
    sandloader::Discovery edge;
    for (auto path : {"empty/new.bin", "root-new.bin", "empty/another.bin"}) {
        auto mod = sandloader::classify({}, std::string("parent-edge.rpf/") + path);
        mod.generated = sandloader::Bytes{'E'};
        sandloader::add_override(edge, std::move(mod));
    }
    result = sandloader::build_patches(root, edge);
    CHECK(result.diagnostics.size() == 3);
    CHECK(std::all_of(result.diagnostics.begin(), result.diagnostics.begin() + 2,
                      [](const auto& message) { return message.find("parent directory") != std::string::npos; }));
    CHECK(result.diagnostics.back().find("additions exceed TOC room") != std::string::npos);
    CHECK(result.patches[0].spans.size() == 1 && result.patches[0].virtual_size == 1024);
    auto edge_output = materialize(disk, result.patches[0]);
    CHECK(std::equal(disk.begin(), disk.end(), edge_output.begin()));
}
int main() {
    try {
        redirect_conflicts();
        CHECK(sandloader::normalize_hook_path(R"(\\GAME\\outer.rpf\)") == "//game//outer.rpf/");
        CHECK(sandloader::normalize(R"(\\GAME\\outer.rpf\)") == "game/outer.rpf");
        auto value = sandloader::classify("unused", "UPDATE--update.rpf/Nested.RPF/file.bin");
        CHECK(value.archive_path == "update/update.rpf/nested.rpf");
        CHECK(value.inner_path == "file.bin");
        sandloader::Discovery d;
        sandloader::add_override(d, sandloader::classify("first", "outer.rpf"));
        sandloader::add_override(d, sandloader::classify("second", "outer.rpf"));
        sandloader::add_override(d, sandloader::classify("leaf", "outer.rpf/a.rpf/file.bin"));
        CHECK(d.overrides.size() == 3);
        CHECK(*sandloader::redirect_for(d, "c:/gta/outer.rpf") == "second");
        CHECK(!sandloader::redirect_for(d, "c:/game/outer.rpf"));
        CHECK(!sandloader::redirect_for(d, sandloader::normalize_hook_path("/game/outer.rpf")));
        CHECK(!sandloader::redirect_for(d, "c:/gta/outer.rpf", true));
        CHECK(sandloader::watched_for(d, "c:/gta/outer.rpf") == "outer.rpf");
        sandloader::ArchivePatch p{"outer.rpf", {{3, {'A', 'A', 'A'}}, {4, {'B', 'B'}}}};
        sandloader::Bytes buffer{'2', '3', '4', '5', '6', '7'};
        CHECK(sandloader::overlay_read(p, 2, buffer, 6) == 6);
        CHECK(buffer == sandloader::Bytes({'2', 'A', 'B', 'B', '6', '7'}));
        p = {"outer.rpf", {{6, {'X', 'Y'}}}, 4, 8};
        buffer = {'d', '?', '?', '?', '?'};
        CHECK(sandloader::overlay_read(p, 3, buffer, 1) == 5);
        CHECK(buffer == sandloader::Bytes({'d', 0, 0, 'X', 'Y'}));
        p = {"outer.rpf", {{0, {'Z'}, true}}, 0, 0};
        buffer = {'a'};
        CHECK(sandloader::overlay_read(p, 0, buffer, 1) == 1 && buffer[0] == 'a');
        auto xml = sandloader::merge_dlc("<Paths>\n</Paths>", {"car", "car"});
        CHECK(xml == "<Paths>\n\t\t<Item>dlcpacks:/car/</Item>\r\n</Paths>");
        CHECK(sandloader::merge_dlc(xml, {"CAR", "car"}) == xml);
        auto lc = sandloader::merge_dlc("<Paths>\n</Paths>", {"lc", "lc", "lc"});
        CHECK(lc == "<Paths>\n\t\t<Item>dlcpacks:/lc/</Item>\r\n</Paths>");
        CHECK(sandloader::merge_dlc("<Paths><Item>dlcpacks:\\LC\\</Item></Paths>", {"lc", "LC"}) ==
              "<Paths><Item>dlcpacks:\\LC\\</Item></Paths>");
        std::string pool = "<PoolName>A</PoolName></Item><PoolSize value=\"1\"/>";
        CHECK(sandloader::raise_minimum(pool, "<PoolName>A</PoolName>", "<PoolSize value=\"", 700));
        CHECK(pool.ends_with("700\"/>"));
        sandloader::Bytes input(4096, 'Q');
        CHECK(sandloader::inflate_raw(sandloader::deflate_raw(input), input.size()) == input);
        auto root =
            sandloader::fs::temp_directory_path() / ("sandloader-core-" + std::to_string(std::random_device{}()));
        write_test_crypto(root);
        physical_tail_replacements(root / "physical-tail");
        discovery_boundaries(root / "discovery");
        generation_selection(root / "generation");
        stored_entry_names(root);
        deferred_conflicts(root);
        addition_header_limits(root);
        binary_additions(root);
        detailed_trace(root);
        directory_additions(root);
        auto leaf = fixture({{"file.bin", sandloader::Bytes(256, 'O')}});
        auto child = fixture({{"a.bin", sandloader::Bytes(8, 'A')}, {"b.rpf", leaf}});
        auto original = fixture({{"a.rpf", child}, {"plain.bin", sandloader::Bytes(16, 'P')}});
        write_file(root / "outer.rpf", original);
        sandloader::Bytes noise(1536);
        std::mt19937 random(5721);
        for (auto& b : noise) b = static_cast<std::uint8_t>(random());
        write_file(root / "grown.bin", noise);
        write_file(root / "leaf.bin", sandloader::Bytes(256, 'M'));
        sandloader::Discovery build;
        sandloader::add_override(build, sandloader::classify(root / "grown.bin", "outer.rpf/a.rpf/a.bin"));
        sandloader::add_override(build, sandloader::classify(root / "leaf.bin", "outer.rpf/a.rpf/b.rpf/file.bin"));
        auto result = sandloader::build_patches(root, build);
        CHECK(result.diagnostics.empty());
        CHECK(result.patches.size() == 1);
        auto patched = materialize(original, result.patches[0]);
        write_file(root / "patched.rpf", patched);
        sandloader::ArchiveFile file(root / "patched.rpf");
        auto outer = sandloader::read_toc(file, 0);
        auto new_base = outer.entries[1].offset();
        CHECK(new_base >= original.size());
        auto a = sandloader::read_toc(file, new_base);
        CHECK(sandloader::read_binary(file, a, 1, new_base) == noise);
        auto b_base = new_base + a.entries[2].offset();
        auto b = sandloader::read_toc(file, b_base);
        CHECK(sandloader::read_binary(file, b, 1, b_base) == sandloader::Bytes(256, 'O'));
        build.overrides.erase(build.overrides.begin());
        result = sandloader::build_patches(root, build);
        CHECK(result.diagnostics.empty());
        CHECK(result.patches[0].original_size == 0 && result.patches[0].virtual_size == 0);
        CHECK(result.patches[0].spans.back().bytes.size() == 16);
        CHECK(result.patches[0].spans.back().offset > 512);
        write_file(root / "fitting.rpf", materialize(original, result.patches[0]));
        sandloader::ArchiveFile fitting(root / "fitting.rpf");
        outer = sandloader::read_toc(fitting, 0);
        auto old_base = outer.entries[1].offset();
        a = sandloader::read_toc(fitting, old_base);
        b_base = old_base + a.entries[2].offset();
        b = sandloader::read_toc(fitting, b_base);
        CHECK(sandloader::read_binary(fitting, b, 1, b_base) == sandloader::Bytes(256, 'M'));
        write_file(root / "deep.bin", noise);
        build.overrides[0].disk_path = root / "deep.bin";
        result = sandloader::build_patches(root, build);
        CHECK(result.diagnostics.size() == 1 && result.diagnostics[0].find("deeper than one") != std::string::npos);
        CHECK(materialize(original, result.patches[0]) == original);
        sandloader::Discovery additions;
        sandloader::add_override(additions, sandloader::classify(root / "leaf.bin", "outer.rpf/new.bin"));
        sandloader::add_override(additions, sandloader::classify(root / "leaf.bin", "outer.rpf/new.bin"));
        result = sandloader::build_patches(root, additions);
        CHECK(result.diagnostics.empty());
        CHECK(result.patches[0].spans.back().offset == 0 && result.patches[0].spans.back().bytes.size() > 16);
        write_file(root / "additions.rpf", materialize(original, result.patches[0]));
        sandloader::ArchiveFile added(root / "additions.rpf");
        auto with_added = sandloader::read_toc(added, 0);
        CHECK(with_added.entries[0].count == 4);
        CHECK(with_added.name(2) == "new.bin" && with_added.name(3) == "new.bin");
        CHECK(sandloader::read_binary(added, with_added, 2) == sandloader::Bytes(256, 'M'));
        auto invalid = original;
        invalid[12] = 0xff;
        invalid[13] = 0xff;
        invalid[14] = 0xff;
        invalid[15] = 0xff;
        write_file(root / "encrypted.rpf", invalid);
        bool rejected = false;
        try {
            sandloader::ArchiveFile encrypted(root / "encrypted.rpf");
            sandloader::read_toc(encrypted, 0);
        } catch (const std::runtime_error& e) {
            rejected = std::string(e.what()).find("encrypted") != std::string::npos;
        }
        CHECK(rejected);
        sandloader::Toc reserved;
        reserved.names = {0};
        sandloader::Entry reserved_entry;
        reserved_entry.blocks = 0x7fffff;
        reserved.entries = {reserved_entry};
        rejected = false;
        try {
            sandloader::encode_toc(reserved);
        } catch (const std::runtime_error&) { rejected = true; }
        CHECK(rejected);
        // A later original-metadata payload leaves an earlier relocation edit selected.
        auto same_input = sandloader::Bytes(200, 'P');
        auto compressed = sandloader::deflate_raw(same_input);
        auto conflict_disk = fixture({{"plain.bin", compressed}});
        write_file(root / "conflict.rpf", conflict_disk);
        {
            sandloader::ArchiveFile conflict(root / "conflict.rpf");
            auto c = sandloader::read_toc(conflict, 0);
            c.entries[1].stored = static_cast<std::uint32_t>(compressed.size());
            c.entries[1].size = 200;
            auto header = sandloader::encode_toc(c);
            std::copy(header.begin(), header.end(), conflict_disk.begin());
        }
        write_file(root / "conflict.rpf", conflict_disk);
        write_file(root / "same.bin", same_input);
        sandloader::Discovery conflicts;
        sandloader::add_override(conflicts, sandloader::classify(root / "grown.bin", "conflict.rpf/plain.bin"));
        sandloader::add_override(conflicts, sandloader::classify(root / "same.bin", "conflict.rpf/plain.bin"));
        result = sandloader::build_patches(root, conflicts);
        CHECK(result.diagnostics.empty());
        CHECK(result.patches[0].spans.back().offset == 32 && result.patches[0].spans.back().bytes.size() == 16);
        write_file(root / "conflict-result.rpf", materialize(conflict_disk, result.patches[0]));
        sandloader::ArchiveFile conflict_result(root / "conflict-result.rpf");
        auto c = sandloader::read_toc(conflict_result, 0);
        CHECK(c.entries[1].offset() >= conflict_disk.size());
        CHECK(sandloader::read_binary(conflict_result, c, 1) == noise);
        additions.overrides.resize(1);
        additions.overrides[0] = sandloader::classify(root / "leaf.bin", "outer.rpf/" + std::string(450, 'n'));
        result = sandloader::build_patches(root, additions);
        CHECK(result.diagnostics.size() == 1 && result.diagnostics[0].find("TOC room") != std::string::npos);
        CHECK(result.patches[0].virtual_size > original.size());
        CHECK(result.patches[0].virtual_size % 512 == 0);
        CHECK(result.patches[0].spans.size() == 1 && result.patches[0].spans[0].offset >= original.size());
        write_file(root / "no-room.rpf", materialize(original, result.patches[0]));
        sandloader::ArchiveFile no_room(root / "no-room.rpf");
        CHECK(sandloader::read_toc(no_room, 0).entries.size() == 3);
        const std::string stock_dlc = "<Paths>\n</Paths>";
        const std::string stock_config = "<PoolName>FragmentStore</PoolName><PoolSize value=\"1\"/>";
        auto update_disk = update_fixture(stock_dlc, stock_config);
        write_file(root / "update/update.rpf", update_disk);
        sandloader::Discovery auto_dlc;
        sandloader::add_override(auto_dlc, sandloader::classify("unused", "update/x64/dlcpacks/car/dlc.rpf"));
        CHECK(auto_dlc.watched.empty());
        result = sandloader::build_patches(root, auto_dlc);
        CHECK(result.diagnostics.empty() && result.patches.size() == 1);
        CHECK(auto_dlc.watched.empty());
        write_file(root / "auto-xml.rpf", materialize(update_disk, result.patches[0]));
        sandloader::ArchiveFile auto_xml(root / "auto-xml.rpf");
        auto xml_toc = sandloader::read_toc(auto_xml, 0);
        auto dlc_bytes = sandloader::read_binary(auto_xml, xml_toc, 3);
        auto config_bytes = sandloader::read_binary(auto_xml, xml_toc, 4);
        CHECK(std::string(dlc_bytes.begin(), dlc_bytes.end()).find("dlcpacks:/car/") != std::string::npos);
        CHECK(std::string(config_bytes.begin(), config_bytes.end()).find("65000") != std::string::npos);
        // Preserve fixture files for inspection; each run uses its own temporary directory.
        std::cout << "nested repack, original descendant addresses and fitting overrides passed\n";
        std::cout << "duplicate additions, deep growth rejection and encrypted TOC rejection passed\n";
        std::cout << "conflicting relocation metadata, TOC-space fallback and generated XML patches passed\n";
        std::cout << "fixtures: " << root.string() << '\n';
        std::cout << "routing, read overlays, XML and compression passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
