#include "fixtures.hpp"
#include "sandloader/build_cache.hpp"
#include "sandloader/cache.hpp"
#include "sandloader/crypto.hpp"
#include <iostream>
#include <random>

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)

sandloader::Discovery package_mods() {
    sandloader::Discovery result;
    result.packages.push_back({});
    return result;
}
// These fixtures compose OPEN archives on Enhanced as an in-game OPEN reader would read them, so the NG rebuild of
// whole OPEN archives (rebuild_tests.cpp) is declined, as with [Loader] RebuildOpenArchives=0.
sandloader::BuildResult build(const sandloader::fs::path& root, const sandloader::Discovery& mods,
                              const sandloader::fs::path& module, bool enhanced) {
    auto options = sandloader::build_cache_options((module.empty() ? root : module) / "SandLoader.ini");
    options.rebuild_wanted = [](const sandloader::Override&, std::string_view) { return false; };
    return sandloader::build_patches(root, mods, module, enhanced, {}, {}, &options);
}
void add(sandloader::Discovery& mods, const sandloader::fs::path& disk, const std::string& path, int priority) {
    auto mod = sandloader::classify(disk, path);
    mod.priority = priority;
    mod.mod_id = std::to_string(priority);
    sandloader::add_override(mods, std::move(mod));
}
void root_composition(const sandloader::fs::path& root, bool enhanced) {
    write_test_crypto(root);
    auto stock = fixture({{"file.bin", {'S'}}, {"stock.bin", {'S'}}});
    auto replacement = fixture({{"whole.bin", sandloader::Bytes(900, 'W')}, {"file.bin", {'W'}}});
    write_file(root / "outer.rpf", stock);
    write_file(root / "whole.rpf", replacement);
    write_file(root / "loose.bin", {'H', 'I'});
    sandloader::Bytes cache(1024);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    std::copy_n(stock.begin(), 512, cache.begin() + 64);
    if (enhanced) write_file(root / "rpf.cache", cache);
    auto mods = package_mods();
    add(mods, root / "whole.rpf", "outer.rpf", 100);
    add(mods, root / "loose.bin", "outer.rpf/file.bin", 200);
    auto result = build(root, mods, {}, enhanced);
    CHECK(result.diagnostics.empty() && result.patches.size() == 1);
    write_file(root / "composed.rpf", materialize(replacement, result.patches[0]));
    sandloader::ArchiveFile file(root / "composed.rpf");
    auto toc = sandloader::read_toc(file, 0);
    CHECK(toc.find("whole.bin") && !toc.find("stock.bin"));
    CHECK(sandloader::read_binary(file, toc, *toc.find("file.bin")) == sandloader::Bytes({'H', 'I'}));
    CHECK(sandloader::read_binary(file, toc, *toc.find("whole.bin")) == sandloader::Bytes(900, 'W'));
    if (enhanced) {
        CHECK(!result.patched_cache.empty());
        auto committed = sandloader::read_loose(result.patched_cache), encoded = sandloader::encode_toc(toc);
        CHECK(std::equal(encoded.begin(), encoded.end(), committed.begin() + 64));
        CHECK(sandloader::read_loose(root / "rpf.cache") == cache);
    }
    CHECK(sandloader::read_loose(root / "outer.rpf") == stock);
    CHECK(sandloader::read_loose(root / "whole.rpf") == replacement);
}
void nested_composition(const sandloader::fs::path& root, bool enhanced) {
    write_test_crypto(root);
    auto old_child = fixture({{"file.bin", {'S'}}, {"stock.bin", {'S'}}});
    auto new_child = fixture({{"file.bin", {'W'}}, {"whole.bin", {'W'}}});
    auto stock = fixture({{"child.rpf", old_child}, {"sibling.bin", {'K'}}});
    write_file(root / "outer.rpf", stock);
    write_file(root / "whole.rpf", new_child);
    sandloader::Bytes loose(1700);
    std::mt19937 random(1700);
    for (auto& byte : loose) byte = static_cast<std::uint8_t>(random());
    write_file(root / "loose.bin", loose);
    sandloader::Bytes cache(2048);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    std::copy_n(stock.begin(), 512, cache.begin() + 64);
    std::copy_n(old_child.begin(), 512, cache.begin() + 1024);
    if (enhanced) write_file(root / "rpf.cache", cache);
    auto mods = package_mods();
    add(mods, root / "whole.rpf", "outer.rpf/child.rpf", 100);
    add(mods, root / "loose.bin", "outer.rpf/child.rpf/file.bin", 200);
    write_file(root / "addition.bin", {'A'});
    add(mods, root / "addition.bin", "outer.rpf/child.rpf/new.bin", 200);
    auto result = build(root, mods, {}, enhanced);
    CHECK(result.diagnostics.empty() && result.patches.size() == 1);
    write_file(root / "composed.rpf", materialize(stock, result.patches[0]));
    sandloader::ArchiveFile file(root / "composed.rpf");
    auto toc = sandloader::read_toc(file, 0);
    auto child = toc.entries[*toc.find("child.rpf")];
    CHECK(child.stored == 0 && child.encrypted == 0);
    auto nested = sandloader::read_toc(file, child.offset(), nullptr, "child.rpf", child.length());
    CHECK(nested.find("whole.bin") && !nested.find("stock.bin"));
    CHECK(sandloader::read_binary(file, nested, *nested.find("file.bin"), child.offset()) == loose);
    CHECK(sandloader::read_binary(file, nested, *nested.find("new.bin"), child.offset()) == sandloader::Bytes{'A'});
    CHECK(sandloader::read_binary(file, toc, *toc.find("sibling.bin")) == sandloader::Bytes{'K'});
    std::vector<std::string> sources;
    sandloader::Bytes sample(1);
    sandloader::overlay_read(result.patches[0], child.offset() + nested.entries[*nested.find("file.bin")].offset(),
                             sample, 0,
                             sandloader::Trace([&](std::string_view source) { sources.emplace_back(source); }));
    CHECK(std::find(sources.begin(), sources.end(), "outer.rpf/child.rpf/file.bin") != sources.end());
    CHECK(std::find(sources.begin(), sources.end(), "outer.rpf/child.rpf/new.bin") == sources.end());
    if (enhanced) {
        CHECK(!result.patched_cache.empty());
        auto committed = sandloader::read_loose(result.patched_cache);
        auto root_toc = sandloader::encode_toc(toc), child_toc = sandloader::encode_toc(nested);
        CHECK(std::equal(root_toc.begin(), root_toc.end(), committed.begin() + 64));
        CHECK(std::equal(child_toc.begin(), child_toc.end(), committed.begin() + 1024));
        CHECK(sandloader::read_loose(root / "rpf.cache") == cache);
    }
    CHECK(sandloader::read_loose(root / "outer.rpf") == stock);
    CHECK(sandloader::read_loose(root / "whole.rpf") == new_child);
}
void untouched_descendant_cache(const sandloader::fs::path& root) {
    write_test_crypto(root);
    auto old_child = fixture({{"old.bin", {'O'}}}), new_child = fixture({{"new.bin", {'N'}}});
    auto stock = fixture({{"child.rpf", old_child}, {"stock.bin", {'S'}}});
    auto whole = fixture({{"child.rpf", new_child}, {"whole.bin", {'W'}}});
    write_file(root / "outer.rpf", stock);
    write_file(root / "whole.rpf", whole);
    sandloader::Bytes cache(2048);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    std::copy_n(stock.begin(), 512, cache.begin() + 64);
    std::copy_n(old_child.begin(), 512, cache.begin() + 1024);
    write_file(root / "rpf.cache", cache);
    auto mods = package_mods();
    add(mods, root / "whole.rpf", "outer.rpf", 100);
    auto result = build(root, mods, {}, true);
    CHECK(result.diagnostics.empty() && result.patches.size() == 1 && !result.patched_cache.empty());
    auto committed = sandloader::read_loose(result.patched_cache);
    CHECK(std::equal(whole.begin(), whole.begin() + 80, committed.begin() + 64));
    CHECK(std::equal(new_child.begin(), new_child.begin() + 64, committed.begin() + 1024));
}
void deep_composition(const sandloader::fs::path& root) {
    write_test_crypto(root);
    auto old_leaf = fixture({{"file.bin", {'S'}}}), new_leaf = fixture({{"file.bin", {'W'}}});
    auto stock = fixture({{"child.rpf", fixture({{"leaf.rpf", old_leaf}})}});
    write_file(root / "outer.rpf", stock);
    write_file(root / "whole.rpf", new_leaf);
    write_file(root / "loose.bin", sandloader::Bytes(4000, 'H'));
    auto mods = package_mods();
    add(mods, root / "whole.rpf", "outer.rpf/child.rpf/leaf.rpf", 100);
    add(mods, root / "loose.bin", "outer.rpf/child.rpf/leaf.rpf/file.bin", 200);
    auto result = build(root, mods, {}, false);
    CHECK(result.diagnostics.empty() && result.patches.size() == 1);
    write_file(root / "composed.rpf", materialize(stock, result.patches[0]));
    sandloader::ArchiveFile file(root / "composed.rpf");
    auto toc = sandloader::read_toc(file, 0);
    auto child = toc.entries[*toc.find("child.rpf")];
    toc = sandloader::read_toc(file, child.offset());
    auto leaf = toc.entries[*toc.find("leaf.rpf")];
    auto base = child.offset() + leaf.offset();
    toc = sandloader::read_toc(file, base);
    CHECK(sandloader::read_binary(file, toc, *toc.find("file.bin"), base) == sandloader::Bytes(4000, 'H'));
    std::vector<std::string> sources;
    sandloader::Bytes sample(1);
    sandloader::overlay_read(result.patches[0], base + toc.entries[*toc.find("file.bin")].offset(), sample, 0,
                             sandloader::Trace([&](std::string_view source) { sources.emplace_back(source); }));
    CHECK(std::find(sources.begin(), sources.end(), "outer.rpf/child.rpf/leaf.rpf/file.bin") != sources.end());
}
void atomic_cache_failure(const sandloader::fs::path& root) {
    write_test_crypto(root);
    auto stock = fixture({{"old.bin", {'S'}}});
    auto whole = fixture({{"a.bin", {'A'}}, {"b.bin", {'B'}}, {"c.bin", {'C'}}});
    write_file(root / "outer.rpf", stock);
    write_file(root / "whole.rpf", whole);
    write_file(root / "other.rpf", fixture({{"other.bin", {'O'}}}));
    sandloader::Bytes cache(144);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    std::copy_n(stock.begin(), 80, cache.begin() + 64);
    write_file(root / "rpf.cache", cache);
    auto mods = package_mods();
    add(mods, root / "whole.rpf", "outer.rpf", 100);
    add(mods, root / "whole.rpf", "other.rpf", 100);
    auto result = build(root, mods, {}, true);
    CHECK(result.patches.empty() && result.patched_cache.empty() && result.failed_archives.size() == 2);
    CHECK(std::any_of(result.diagnostics.begin(), result.diagnostics.end(), [](const auto& message) {
        return message.find("exceeds cached TOC room") != std::string::npos;
    }));
    CHECK(sandloader::read_loose(root / "rpf.cache") == cache);

    cache.resize(1024);
    write_file(root / "rpf.cache", cache);
    auto blocked = root / "blocked";
    sandloader::fs::create_directories(blocked / "SandLoader/cache/rpf.cache.new");
    result = build(root, mods, blocked, true);
    CHECK(result.patches.empty() && result.patched_cache.empty() && result.failed_archives.size() == 2);
    CHECK(std::any_of(result.diagnostics.begin(), result.diagnostics.end(), [](const auto& message) {
        return message.find("temporary file open failed") != std::string::npos;
    }));
}
void suppression_discovery(const sandloader::fs::path& root) {
    write_test_crypto(root);
    auto stock = fixture({{"file.bin", {'S'}}}), whole = fixture({{"file.bin", {'W'}}});
    write_file(root / "outer.rpf", stock);
    const std::string manifest = R"({"name":"Whole"})";
    write_file(root / "SandLoader/mods/Whole/mod.json", sandloader::Bytes(manifest.begin(), manifest.end()));
    write_file(root / "SandLoader/mods/Whole/outer.rpf", whole);
    write_file(root / "SandLoader/mods/outer.rpf/file.bin", {'L'});
    auto mods = sandloader::discover(root / "SandLoader/mods");
    CHECK(mods.packages.size() == 1 && mods.overrides.size() == 1);
    auto result = build(root, mods, {}, false);
    CHECK(result.diagnostics.empty() && result.patches.size() == 1);
    write_file(root / "composed.rpf", materialize(whole, result.patches[0]));
    sandloader::ArchiveFile file(root / "composed.rpf");
    auto toc = sandloader::read_toc(file, 0);
    CHECK(sandloader::read_binary(file, toc, *toc.find("file.bin")) == sandloader::Bytes{'W'});
}
void crypto_failure(const sandloader::fs::path& root) {
    write_file(root / "SandLoader.keys/aes.bin", {'X'});
    write_file(root / "whole.rpf", fixture({{"file.bin", {'W'}}}));
    auto mods = package_mods();
    add(mods, root / "whole.rpf", "outer.rpf", 100);
    add(mods, root / "whole.rpf", "other.rpf", 100);
    auto result = build(root, mods, {}, false);
    CHECK(result.patches.empty() && result.failed_archives.size() == 2);
    CHECK(result.diagnostics.size() == 1 &&
          result.diagnostics[0].find("invalid crypto material length") != std::string::npos);
}
void invalid_cache_header(const sandloader::fs::path& root) {
    write_test_crypto(root);
    write_file(root / "whole.rpf", fixture({{"file.bin", {'W'}}}));
    auto mods = package_mods();
    add(mods, root / "whole.rpf", "outer.rpf", 100);
    for (auto bytes : {sandloader::Bytes(64), sandloader::Bytes(1024)}) {
        write_file(root / "rpf.cache", bytes);
        auto result = build(root, mods, {}, true);
        CHECK(result.patches.empty() && result.patched_cache.empty() && result.failed_archives.size() == 1);
        CHECK(result.diagnostics.size() == 1);
        CHECK(result.diagnostics[0].find(bytes.size() == 64 ? "too short" : "missing HSHR") != std::string::npos);
    }
}
void package_dlc_registration(const sandloader::fs::path& root, bool enhanced) {
    write_test_crypto(root);
    auto stock = update_fixture("<Paths>\n</Paths>", "<PoolName>FragmentStore</PoolName><PoolSize value=\"1\"/>");
    write_file(root / "update/update.rpf", stock);
    const std::string manifest = R"({"name":"DLC"})";
    write_file(root / "SandLoader/mods/Car/mod.json", sandloader::Bytes(manifest.begin(), manifest.end()));
    write_file(root / "SandLoader/mods/Car/update/x64/dlcpacks/car/dlc.rpf", fixture({{"file.bin", {'D'}}}));
    sandloader::Bytes cache(1024);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    std::copy_n(stock.begin(), 512, cache.begin() + 64);
    if (enhanced) write_file(root / "rpf.cache", cache);
    auto mods = sandloader::discover(root / "SandLoader/mods");
    CHECK(mods.overrides.size() == 1 && mods.dlc_packs == std::vector<std::string>{"car"});
    CHECK(std::find(mods.watched.begin(), mods.watched.end(), "update/update.rpf") != mods.watched.end());
    auto result = build(root, mods, {}, enhanced);
    CHECK(result.diagnostics.empty() && result.patches.size() == 2);
    auto patch = std::find_if(result.patches.begin(), result.patches.end(),
                              [](const auto& item) { return item.path == "update/update.rpf"; });
    CHECK(patch != result.patches.end());
    write_file(root / "composed.rpf", materialize(stock, *patch));
    sandloader::ArchiveFile file(root / "composed.rpf");
    auto toc = sandloader::read_toc(file, 0);
    auto bytes = sandloader::read_binary(file, toc, *toc.find("common/data/dlclist.xml"));
    CHECK(std::string(bytes.begin(), bytes.end()).find("dlcpacks:/car/") != std::string::npos);
    bytes = sandloader::read_binary(file, toc, *toc.find("common/data/gameconfig.xml"));
    CHECK(std::string(bytes.begin(), bytes.end()).find("65000") != std::string::npos);
    CHECK(sandloader::read_loose(root / "update/update.rpf") == stock);
    if (enhanced) CHECK(!result.patched_cache.empty() && sandloader::read_loose(root / "rpf.cache") == cache);
    auto blocked = root / "blocked";
    sandloader::fs::create_directories(blocked / "SandLoader/cache/dlclist.xml");
    result = build(root, mods, blocked, enhanced);
    CHECK(result.patches.empty() && result.patched_cache.empty() && result.failed_archives.size() == 1);
    CHECK(std::any_of(result.diagnostics.begin(), result.diagnostics.end(), [](const auto& message) {
        return message.find("generated XML temporary file open failed") != std::string::npos;
    }));
}
sandloader::Bytes encrypted_archive(const sandloader::fs::path& root, sandloader::Bytes bytes, const std::string& name,
                                    std::uint32_t encryption, const sandloader::Crypto& crypto, bool payload) {
    write_file(root / "plain.rpf", bytes);
    sandloader::ArchiveFile file(root / "plain.rpf");
    auto toc = sandloader::read_toc(file, 0);
    toc.source_name = name;
    toc.source_length = bytes.size();
    toc.encryption = encryption;
    if (payload) {
        auto& entry = toc.entries[*toc.find("file.bin")];
        entry.encrypted = 1;
        crypto.transform(std::span(bytes).subspan(entry.offset(), entry.length()), sandloader::rpf_ng, "file.bin",
                         entry.size, true);
    }
    auto prefix = sandloader::encode_toc(toc, &crypto);
    std::copy(prefix.begin(), prefix.end(), bytes.begin());
    return bytes;
}
void encrypted_composition(const sandloader::fs::path& root) {
    sandloader::fs::create_directories(root / "SandLoader.keys");
    for (auto name : {"aes.bin", "ng-decrypt.bin", "ng-encrypt.bin"})
        sandloader::fs::copy_file(sandloader::fs::current_path() / "crypto-fixtures/SandLoader.keys" / name,
                                  root / "SandLoader.keys" / name, sandloader::fs::copy_options::overwrite_existing);
    auto crypto = sandloader::Crypto::load(root / "SandLoader.keys");
    sandloader::Bytes grown(1700);
    std::mt19937 random(6173);
    for (auto& byte : grown) byte = static_cast<std::uint8_t>(random());
    write_file(root / "loose.bin", grown);
    for (auto encryption : {sandloader::rpf_aes, sandloader::rpf_ng})
        for (bool enhanced : {false, true}) {
            auto old_child = encrypted_archive(root, fixture({{"file.bin", sandloader::Bytes(100, 'S')}}), "child.rpf",
                                               encryption, crypto, true);
            auto new_child = encrypted_archive(root, fixture({{"file.bin", sandloader::Bytes(100, 'W')}}), "child.rpf",
                                               encryption, crypto, true);
            auto stock = encrypted_archive(root, fixture({{"child.rpf", old_child}, {"old.bin", {'O'}}}), "outer.rpf",
                                           encryption, crypto, false);
            auto whole =
                encrypted_archive(root, fixture({{"child.rpf", new_child}, {"whole.bin", sandloader::Bytes(600, 'W')}}),
                                  "outer.rpf", encryption, crypto, false);
            write_file(root / "outer.rpf", stock);
            write_file(root / "whole.rpf", whole);
            sandloader::Bytes cache(2048);
            cache[0] = 'H';
            cache[1] = 'S';
            cache[2] = 'H';
            cache[3] = 'R';
            std::copy_n(stock.begin(), 512, cache.begin() + 64);
            std::copy_n(old_child.begin(), 512, cache.begin() + 1024);
            write_file(root / "rpf.cache", cache);
            auto mods = package_mods();
            add(mods, root / "whole.rpf", "outer.rpf", 100);
            add(mods, root / "loose.bin", "outer.rpf/child.rpf/file.bin", 200);
            auto result = build(root, mods, {}, enhanced);
            CHECK(result.diagnostics.empty() && result.patches.size() == 1);
            write_file(root / "composed.rpf", materialize(whole, result.patches[0]));
            sandloader::ArchiveFile file(root / "composed.rpf");
            auto toc = sandloader::read_toc(file, 0, &crypto, "outer.rpf", file.size());
            CHECK(toc.find("whole.bin") && !toc.find("old.bin"));
            auto child = toc.entries[*toc.find("child.rpf")];
            auto nested = sandloader::read_toc(file, child.offset(), &crypto, "child.rpf", child.length());
            CHECK(sandloader::read_binary(file, nested, *nested.find("file.bin"), child.offset(), &crypto) == grown);
            CHECK(sandloader::read_binary(file, toc, *toc.find("whole.bin"), 0, &crypto) ==
                  sandloader::Bytes(600, 'W'));
            if (enhanced) {
                CHECK(!result.patched_cache.empty());
                sandloader::ArchiveFile cached(result.patched_cache);
                auto cached_root = sandloader::read_toc(cached, 64, &crypto, "outer.rpf", file.size());
                auto cached_child = sandloader::read_toc(cached, 1024, &crypto, "child.rpf", child.length());
                CHECK(cached_root.entries == toc.entries && cached_root.names == toc.names);
                CHECK(cached_child.entries == nested.entries && cached_child.names == nested.names);
            }
            CHECK(sandloader::read_loose(root / "outer.rpf") == stock &&
                  sandloader::read_loose(root / "whole.rpf") == whole);
        }
}
void missing_parent_directories(const sandloader::fs::path& root) {
    write_test_crypto(root);
    auto disk = fixture({{"keep.bin", {'K'}}});
    write_file(root / "outer.rpf", disk);
    auto child = fixture({{"cloud.bin", {'C'}}});
    write_file(root / "clouds.rpf", child);
    write_file(root / "new.bin", {'N'});
    auto mods = package_mods();
    add(mods, root / "clouds.rpf", "outer.rpf/x64/levels/gta5/cloudhats/v_clouds.rpf", 100);
    add(mods, root / "new.bin", "outer.rpf/common/data/new.meta", 100);
    auto result = build(root, mods, {}, false);
    CHECK(result.diagnostics.empty() && result.patches.size() == 1);
    write_file(root / "output.rpf", materialize(disk, result.patches[0]));
    sandloader::ArchiveFile file(root / "output.rpf");
    auto toc = sandloader::read_toc(file, 0);
    auto nested_index = toc.find("x64/levels/gta5/cloudhats/v_clouds.rpf");
    CHECK(nested_index);
    const auto& entry = toc.entries[*nested_index];
    auto nested = sandloader::read_toc(file, entry.offset(), nullptr, "v_clouds.rpf", entry.length());
    CHECK(sandloader::read_binary(file, nested, *nested.find("cloud.bin"), entry.offset()) == sandloader::Bytes{'C'});
    CHECK(sandloader::read_binary(file, toc, *toc.find("common/data/new.meta")) == sandloader::Bytes{'N'});
    CHECK(sandloader::read_binary(file, toc, *toc.find("keep.bin")) == sandloader::Bytes{'K'});
}
void expanded_cached_directory(const sandloader::fs::path& root, std::uint32_t encryption) {
    write_test_crypto(root);
    auto ng = sandloader::read_loose(sandloader::fs::current_path() / "crypto-fixtures/SandLoader.keys/ng-decrypt.bin");
    write_file(root / "SandLoader.keys/ng-decrypt.bin", ng);
    sandloader::Crypto crypto(sandloader::Bytes(32, 0x53), std::move(ng));
    auto disk = fixture({{"keep.bin", {'K'}}});
    write_file(root / "outer.rpf", disk);
    {
        sandloader::ArchiveFile plain(root / "outer.rpf");
        auto toc = sandloader::read_toc(plain, 0);
        toc.encryption = encryption;
        auto prefix = sandloader::encode_toc(toc, &crypto);
        std::copy(prefix.begin(), prefix.end(), disk.begin());
    }
    write_file(root / "outer.rpf", disk);
    sandloader::Bytes cache(4096);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    std::copy_n(disk.begin(), 512, cache.begin() + 64);
    write_file(root / "rpf.cache", cache);
    auto mods = package_mods();
    write_file(root / "new.bin", {'N', 'E', 'W'});
    add(mods, root / "new.bin", "outer.rpf/keep.bin", 100);
    for (unsigned i = 0; i < 24; ++i)
        add(mods, root / "new.bin", "outer.rpf/new/path/added-long-file-" + std::to_string(i) + ".bin", 100);
    auto result = build(root, mods, {}, true);
    CHECK(result.diagnostics.empty() && result.patches.size() == 1 && !result.patched_cache.empty());
    const auto& patch = result.patches[0];
    write_file(root / "output.rpf", materialize(disk, patch));
    sandloader::ArchiveFile file(root / "output.rpf"), cached(result.patched_cache);
    auto physical = sandloader::read_toc(file, 0, &crypto, "outer.rpf", patch.virtual_size);
    auto expanded = sandloader::read_toc(cached, 64, &crypto, "outer.rpf", patch.virtual_size);
    CHECK(physical.entries.size() == 2 && !physical.find("new/path/added-long-file-0.bin"));
    CHECK(sandloader::read_binary(file, physical, *physical.find("keep.bin")) == sandloader::Bytes({'N', 'E', 'W'}));
    CHECK(sandloader::read_binary(file, expanded, *expanded.find("keep.bin")) == sandloader::Bytes({'N', 'E', 'W'}));
    for (unsigned i = 0; i < 24; ++i) {
        auto index = expanded.find("new/path/added-long-file-" + std::to_string(i) + ".bin");
        CHECK(index);
        CHECK(sandloader::read_binary(file, expanded, *index) == sandloader::Bytes({'N', 'E', 'W'}));
    }
    std::fill(cache.begin() + 64, cache.end(), 0);
    write_file(root / "rpf.cache", cache);
    result = build(root, mods, {}, true);
    CHECK(!result.diagnostics.empty() && result.patches.empty() && result.patched_cache.empty());
}
int main(int argc, char** argv) {
    try {
        if (argc == 2) {
            auto game = sandloader::fs::path(argv[1]);
            auto crypto = sandloader::Crypto::load(game / "SandLoader.keys");
            sandloader::ArchiveFile file(game / "update/update.rpf");
            auto toc = sandloader::read_toc(file, 0, &crypto);
            auto installed_cache = sandloader::read_loose(game / "rpf.cache");
            auto installed_header = sandloader::find_cached_toc(installed_cache, file.read(16, 64));
            CHECK(installed_header);
            auto toc_bytes = 16 + toc.entries.size() * 16 + toc.names.size();
            auto physical_room = file.size();
            for (const auto& entry : toc.entries)
                if (entry.kind != sandloader::EntryKind::directory && entry.blocks)
                    physical_room = std::min(physical_room, entry.offset());
            std::cout << "TABLE bytes=" << toc_bytes << " physical_room=" << physical_room
                      << " cached_room=" << sandloader::cached_toc_room(installed_cache, *installed_header, toc_bytes)
                      << std::endl;
            for (auto path : {"x64", "x64/levels", "x64/levels/gta5", "x64/levels/gta5/cloudhats",
                              "x64/levels/gta5/cloudhats/v_clouds.rpf"})
                std::cout << "LOOKUP " << path << " found=" << bool(toc.find(path)) << '\n';
            for (std::size_t i = 0; i < toc.entries.size(); ++i)
                if (toc.name(i).find("cloud") != std::string::npos)
                    std::cout << "CLOUD entry=" << i << " name=" << toc.name(i) << '\n';
            auto mods = sandloader::discover(game / "SandLoader/mods");
            for (const auto& warning : mods.diagnostics) std::cout << "DISCOVERY " << warning << '\n';
            auto output = sandloader::fs::current_path() / "package-installed-fixture";
            sandloader::fs::create_directories(output);
            std::ofstream log(output / "verification.log");
            auto result = sandloader::build_patches(
                game, mods, output, true, sandloader::Trace([&](std::string_view message) { log << message << '\n'; }));
            for (const auto& error : result.diagnostics) std::cout << "BUILD " << error << '\n';
            CHECK(result.diagnostics.empty() && !result.patches.empty());
            auto stock_cache = sandloader::read_loose(game / "rpf.cache");
            auto cache = sandloader::read_loose(result.patched_cache);
            unsigned verified = 0;
            for (const auto& patch : result.patches) {
                sandloader::ArchiveFile original(game / patch.path);
                auto read = [&](std::uint64_t offset, std::size_t length) {
                    sandloader::Bytes bytes(length);
                    auto physical =
                        offset < original.size()
                            ? static_cast<std::size_t>(std::min<std::uint64_t>(length, original.size() - offset))
                            : 0;
                    if (physical) {
                        auto stock = original.read(offset, physical);
                        std::copy(stock.begin(), stock.end(), bytes.begin());
                    }
                    CHECK(sandloader::overlay_read(patch, offset, bytes, physical) == length);
                    return bytes;
                };
                auto header = read(0, 16);
                auto u32 = [&](unsigned offset) {
                    return unsigned(header[offset]) | unsigned(header[offset + 1]) << 8 |
                           unsigned(header[offset + 2]) << 16 | unsigned(header[offset + 3]) << 24;
                };
                auto prefix = read(0, 16 + std::size_t(u32(4)) * 16 + u32(8));
                write_file(output / "patched-toc.bin", prefix);
                sandloader::ArchiveFile metadata(output / "patched-toc.bin");
                auto physical_toc = sandloader::read_toc(metadata, 0, &crypto, original.name(), patch.virtual_size);
                auto cache_header = sandloader::find_cached_toc(stock_cache, original.read(16, 64));
                CHECK(cache_header);
                sandloader::ArchiveFile cached(result.patched_cache);
                auto patched =
                    sandloader::read_toc(cached, *cache_header, &crypto, original.name(), patch.virtual_size);
                for (const auto& mod : mods.overrides) {
                    if (!mod.relative_path.starts_with(patch.path + "/")) continue;
                    auto inner = mod.relative_path.substr(patch.path.size() + 1);
                    auto index = patched.find(inner);
                    CHECK(index);
                    const auto& entry = patched.entries[*index];
                    CHECK(entry.kind == sandloader::EntryKind::binary);
                    if (auto physical_index = physical_toc.find(inner)) {
                        auto physical_entry = physical_toc.entries[*physical_index];
                        physical_entry.name = entry.name;
                        CHECK(physical_entry == entry);
                    }
                    auto payload = read(entry.offset(), static_cast<std::size_t>(entry.length()));
                    if (entry.encrypted == 1)
                        crypto.transform(payload, sandloader::rpf_ng, patched.name(*index), entry.size, false);
                    if (entry.stored) payload = sandloader::inflate_raw(payload, entry.size);
                    CHECK(payload == sandloader::read_loose(mod.disk_path));
                    log << "VERIFIED " << mod.relative_path << " bytes=" << payload.size() << '\n';
                    ++verified;
                }
            }
            CHECK(verified == mods.overrides.size());
            CHECK(sandloader::read_loose(game / "rpf.cache") == stock_cache);
            std::cout << "Verified " << verified << " decoded installed payloads and matching cached TOCs\n";
            std::cout << "Installed package construction passed; output=" << output << '\n';
            return 0;
        }
        auto root = sandloader::fs::current_path() / "package-archive-fixtures";
        missing_parent_directories(root / "missing-parents");
        for (auto mode : {sandloader::rpf_open, sandloader::rpf_aes, sandloader::rpf_ng})
            expanded_cached_directory(root / "expanded-cached-directory" / std::to_string(mode), mode);
        root_composition(root / "root-legacy", false);
        root_composition(root / "root-enhanced", true);
        nested_composition(root / "nested-legacy", false);
        nested_composition(root / "nested-enhanced", true);
        untouched_descendant_cache(root / "untouched-cache");
        deep_composition(root / "deep");
        atomic_cache_failure(root / "atomic-cache");
        suppression_discovery(root / "suppression");
        crypto_failure(root / "crypto-failure");
        invalid_cache_header(root / "invalid-cache");
        package_dlc_registration(root / "dlc-legacy", false);
        package_dlc_registration(root / "dlc-enhanced", true);
        encrypted_composition(root / "encrypted");
        std::cout << "package archive composition passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
