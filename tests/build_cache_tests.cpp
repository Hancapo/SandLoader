#include "sandloader/build_cache.hpp"
#include "fixtures.hpp"
#include <algorithm>
#include <chrono>
#include <format>
#include <set>
#include <iostream>
#include <stdexcept>
#include <thread>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(std::string("line ") + std::to_string(__LINE__) + ": " + #x);               \
    } while (false)
namespace fs = sandloader::fs;
using sandloader::Bytes;

namespace {
Bytes text(std::size_t size, unsigned seed) {
    static constexpr const char* words[] = {"vehicle ", "handling ", "weapon ", "archive ", "stream ", "texture ",
                                            "model ",   "meta ",     "\n",      "<Item>",   "</Item>", "value=\"",
                                            "0.25\" ",  "1.0\" ",    "fMass ",  "fDrag ",   "nFlags "};
    Bytes out;
    std::uint32_t state = seed * 2654435761u + 1;
    while (out.size() < size) {
        state = state * 1664525u + 1013904223u;
        std::string_view word = words[(state >> 16) % std::size(words)];
        out.insert(out.end(), word.begin(), word.end());
    }
    out.resize(size);
    return out;
}
struct Run {
    sandloader::BuildResult result;
    std::string events;
    double ms = 0;
};
Run build(const fs::path& root, const sandloader::Discovery& mods, const sandloader::BuildCacheOptions* options) {
    Run run;
    sandloader::Trace trace([&](std::string_view line) {
        run.events += line;
        run.events += '\n';
    });
    auto started = std::chrono::steady_clock::now();
    run.result = sandloader::build_patches(root, mods, {}, false, trace, {}, options);
    run.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    if (!run.result.diagnostics.empty())
        throw std::runtime_error("build diagnostics: " + run.result.diagnostics.front());
    return run;
}
// Every byte and offset a reader can observe, plus the published state.
bool same(const sandloader::BuildResult& a, const sandloader::BuildResult& b) {
    if (a.patches.size() != b.patches.size() || a.diagnostics != b.diagnostics ||
        a.failed_archives != b.failed_archives)
        return false;
    for (std::size_t i = 0; i < a.patches.size(); ++i) {
        const auto& x = a.patches[i];
        const auto& y = b.patches[i];
        if (x.path != y.path || x.original_size != y.original_size || x.virtual_size != y.virtual_size ||
            x.spans.size() != y.spans.size())
            return false;
        for (std::size_t j = 0; j < x.spans.size(); ++j) {
            const auto& s = x.spans[j];
            const auto& t = y.spans[j];
            if (s.offset != t.offset || s.bytes != t.bytes || s.require_full_read != t.require_full_read ||
                s.source_path != t.source_path || s.sources.size() != t.sources.size())
                return false;
            for (std::size_t k = 0; k < s.sources.size(); ++k)
                if (s.sources[k].offset != t.sources[k].offset || s.sources[k].length != t.sources[k].length ||
                    s.sources[k].path != t.sources[k].path)
                    return false;
        }
    }
    return true;
}
void backdate(const fs::path& path) {
    HANDLE file = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    CHECK(file != INVALID_HANDLE_VALUE);
    FILE_BASIC_INFO basic{};
    GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof basic);
    basic.LastWriteTime.QuadPart -= 24LL * 3600 * 10'000'000;
    basic.ChangeTime.QuadPart -= 24LL * 3600 * 10'000'000;
    const bool ok = SetFileInformationByHandle(file, FileBasicInfo, &basic, sizeof basic) != 0;
    CloseHandle(file);
    CHECK(ok);
}
void touch(const fs::path& path) {
    HANDLE file = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    CHECK(file != INVALID_HANDLE_VALUE);
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER value{{now.dwLowDateTime, now.dwHighDateTime}};
    value.QuadPart += 10'000'000;
    now = {value.LowPart, value.HighPart};
    const bool ok = SetFileTime(file, nullptr, nullptr, &now) != 0;
    CloseHandle(file);
    CHECK(ok);
}
std::vector<fs::path> entry_files(const fs::path& directory) {
    std::vector<fs::path> result;
    for (const auto& item : fs::recursive_directory_iterator(directory / "entries"))
        if (item.is_regular_file()) result.push_back(item.path());
    std::sort(result.begin(), result.end());
    return result;
}
std::size_t leftovers(const fs::path& directory) {
    std::size_t count = 0;
    for (const auto& item : fs::recursive_directory_iterator(directory))
        if (item.path().extension() == ".tmp") ++count;
    return count;
}
// Game root with crypto, an outer archive holding binaries and a nested child archive, plus loose override files.
sandloader::Discovery fixture_game(const fs::path& root,
                                   const std::vector<std::pair<std::string, Bytes>>& replacements) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    write_test_crypto(root);
    auto child = fixture({{"n.bin", Bytes(600, 'n')}});
    std::vector<std::pair<std::string, Bytes>> files{{"child.rpf", child}};
    for (const auto& [name, bytes] : replacements)
        if (name.find('/') == std::string::npos) files.push_back({name, Bytes(64, 'o')});
    write_file(root / "outer.rpf", fixture(files));
    sandloader::Discovery mods;
    for (const auto& [name, bytes] : replacements) {
        auto disk = root / "modfiles" / fs::path(name);
        write_file(disk, bytes);
        sandloader::add_override(mods, sandloader::classify(disk, "outer.rpf/" + name));
    }
    return mods;
}
sandloader::BuildCacheOptions at(const fs::path& directory) {
    sandloader::BuildCacheOptions o;
    o.directory = directory;
    return o;
}

void identical_and_timing(const fs::path& base) {
    auto root = base / "identical";
    auto mods = fixture_game(
        root, {{"big.bin", text(768 * 1024, 1)}, {"small.bin", text(3000, 2)}, {"child.rpf/n.bin", text(500, 3)}});
    for (const auto& item : fs::recursive_directory_iterator(root / "modfiles"))
        if (item.is_regular_file()) backdate(item.path());
    sandloader::BuildCacheOptions off;
    off.enabled = false;
    auto cache = root / "cache";
    auto options = at(cache);
    auto plain = build(root, mods, &off);
    CHECK(!plain.result.cache.enabled && plain.result.cache.hits == 0 && !fs::exists(cache));
    CHECK(plain.events.find("SL201") != std::string::npos);
    auto cold = build(root, mods, &options);
    CHECK(same(plain.result, cold.result));
    CHECK(cold.result.cache.enabled && cold.result.cache.hits == 0 && cold.result.cache.misses == 3 &&
          cold.result.cache.stored == 3);
    CHECK(cold.result.cache.digests_hashed == 3 && entry_files(cache).size() == 3 && fs::exists(cache / "digests.v1"));
    auto warm = build(root, mods, &options);
    CHECK(same(plain.result, warm.result));
    CHECK(warm.result.cache.hits == 3 && warm.result.cache.misses == 0 && warm.result.cache.stored == 0 &&
          warm.result.cache.rejected == 0);
    // Backdated files are past the racy window, so no file is reread or rehashed when its identity is unchanged.
    CHECK(warm.result.cache.digests_reused == 3 && warm.result.cache.digests_hashed == 0);
    CHECK(warm.result.cache.saved_us > 0 &&
          warm.events.find("SL200 CACHE persistent hits=3 misses=0") != std::string::npos);
    CHECK(leftovers(cache) == 0);
    std::cout << std::format(
        "timing: uncached {:.0f} ms, cold cache {:.0f} ms, warm cache {:.0f} ms (768 KiB + 2 small overrides)\n",
        plain.ms, cold.ms, warm.ms);
}
void invalidation(const fs::path& base) {
    auto root = base / "invalidation";
    auto mods =
        fixture_game(root, {{"a.bin", text(4000, 10)}, {"b.bin", text(5000, 11)}, {"child.rpf/n.bin", text(700, 12)}});
    sandloader::BuildCacheOptions off;
    off.enabled = false;
    auto options = at(root / "cache");
    auto check_run = [&](std::size_t hits, std::size_t misses) {
        auto reference = build(root, mods, &off);
        auto run = build(root, mods, &options);
        CHECK(same(reference.result, run.result));
        CHECK(run.result.cache.hits == hits && run.result.cache.misses == misses);
        return run;
    };
    check_run(0, 3);
    check_run(3, 0);
    // Same size, different content.
    auto a = root / "modfiles/a.bin";
    auto changed = text(4000, 10);
    changed[1234] ^= 0x20;
    write_file(a, changed);
    check_run(2, 1);
    check_run(3, 0);
    // Time-only change: the digest is recomputed, the content key is unchanged, so the entry still hits.
    touch(root / "modfiles/b.bin");
    auto touched = check_run(3, 0);
    CHECK(touched.result.cache.digests_hashed >= 1);
    // Size change.
    write_file(a, text(4100, 10));
    check_run(2, 1);
    // Parameter change: the stock entry now declares a stored (padding) length, so its prepared bytes differ.
    {
        auto disk = sandloader::read_loose(root / "outer.rpf");
        sandloader::ArchiveFile file(root / "outer.rpf");
        auto toc = sandloader::read_toc(file, 0);
        auto index = toc.find("b.bin");
        CHECK(index);
        toc.entries[*index].stored = 400;
        auto prefix = sandloader::encode_toc(toc);
        std::copy(prefix.begin(), prefix.end(), disk.begin());
        write_file(root / "outer.rpf", disk);
    }
    check_run(2, 1);
    check_run(3, 0);
}
void key_parameters() {
    sandloader::EntryKeyInputs base;
    base.content_digest = std::string(64, 'a');
    base.content_size = 10;
    base.original.stored = 5;
    base.original.encrypted = 0;
    auto key = sandloader::entry_cache_key(base);
    CHECK(key.size() == 64 && key == sandloader::entry_cache_key(base));
    std::vector<sandloader::EntryKeyInputs> variants(8, base);
    variants[0].content_digest = std::string(64, 'b');
    variants[1].content_size = 11;
    variants[2].original.stored = 6;
    variants[3].original.encrypted = 1;
    variants[4].ng_name = "file.bin";
    variants[5].crypto_identity = std::string(64, 'c');
    variants[6].enhanced = true;
    variants[7].original.kind = sandloader::EntryKind::resource;
    std::set<std::string> keys{key};
    for (const auto& v : variants) keys.insert(sandloader::entry_cache_key(v));
    CHECK(keys.size() == variants.size() + 1);
    // Names and offsets are copied from the stock entry, not cached, so they do not split the cache.
    auto moved = base;
    moved.original.blocks = 99;
    moved.original.name = 7;
    moved.original.size = 1234;
    CHECK(sandloader::entry_cache_key(moved) == key);
    CHECK(sandloader::deflate_identity().find("zopfli-1.0.3 iterations=15") != std::string_view::npos);
    // Crypto identity follows the material.
    sandloader::Crypto first(Bytes(32, 1)), second(Bytes(32, 2));
    CHECK(first.material_digest() != second.material_digest() &&
          first.material_digest() == sandloader::Crypto(Bytes(32, 1)).material_digest());
}
void corruption(const fs::path& base) {
    auto root = base / "corruption";
    auto mods = fixture_game(root, {{"a.bin", text(4000, 20)}, {"b.bin", text(5000, 21)}, {"c.bin", text(6000, 22)}});
    sandloader::BuildCacheOptions off;
    off.enabled = false;
    auto cache = root / "cache";
    auto options = at(cache);
    auto reference = build(root, mods, &off);
    build(root, mods, &options);
    auto files = entry_files(cache);
    CHECK(files.size() == 3);
    auto truncated = sandloader::read_loose(files[0]);
    truncated.resize(truncated.size() - 7);
    write_file(files[0], truncated);
    auto flipped = sandloader::read_loose(files[1]);
    flipped.back() ^= 0xff;
    write_file(files[1], flipped);
    write_file(files[2], Bytes(20, 'x'));
    auto damaged = build(root, mods, &options);
    CHECK(same(reference.result, damaged.result));
    CHECK(damaged.result.cache.rejected == 3 && damaged.result.cache.hits == 0 && damaged.result.cache.stored == 3);
    CHECK(damaged.events.find("SL291") != std::string::npos);
    auto healed = build(root, mods, &options);
    CHECK(same(reference.result, healed.result) && healed.result.cache.hits == 3 && healed.result.cache.rejected == 0);
    // A corrupt identity store is ignored line by line.
    write_file(cache / "digests.v1", Bytes{'g', 'a', 'r', 'b', 'a', 'g', 'e', '\t', 'x', '\n'});
    auto restored = build(root, mods, &options);
    CHECK(same(reference.result, restored.result) && restored.result.cache.hits == 3);
}
void settings_and_location(const fs::path& base) {
    auto root = base / "settings";
    auto mods = fixture_game(root, {{"a.bin", text(3000, 30)}});
    // Default: on, beside the patched cache (<output root>/SandLoader/cache/buildcache).
    auto first = build(root, mods, nullptr);
    CHECK(first.result.cache.enabled && first.result.cache.stored == 1 &&
          first.result.cache.directory == root / "SandLoader" / "cache" / "buildcache");
    CHECK(fs::is_directory(root / "SandLoader/cache/buildcache/entries"));
    {
        std::ofstream ini(root / "SandLoader.ini");
        ini << "[Cache]\nPersistent=0\n";
    }
    CHECK(!sandloader::build_cache_options(root / "SandLoader.ini").enabled);
    auto disabled = build(root, mods, nullptr);
    CHECK(!disabled.result.cache.enabled && disabled.result.cache.hits == 0 &&
          disabled.events.find("SL201") != std::string::npos);
    CHECK(same(first.result, disabled.result));
    {
        std::ofstream ini(root / "SandLoader.ini");
        ini << "[Cache]\nPersistent=1\n";
    }
    auto enabled = build(root, mods, nullptr);
    CHECK(enabled.result.cache.hits == 1 && same(first.result, enabled.result));
    // Read-only lookups never create anything.
    sandloader::BuildCacheOptions read_only = at(root / "absent-cache");
    read_only.read_only = true;
    auto probe = build(root, mods, &read_only);
    CHECK(!fs::exists(root / "absent-cache") && probe.result.cache.misses == 1 && same(first.result, probe.result));
}
void concurrent(const fs::path& base) {
    auto root = base / "concurrent";
    auto mods = fixture_game(
        root, {{"a.bin", text(20000, 40)}, {"b.bin", text(15000, 41)}, {"child.rpf/n.bin", text(900, 42)}});
    sandloader::BuildCacheOptions off;
    off.enabled = false;
    auto cache = root / "cache";
    auto options = at(cache);
    auto reference = build(root, mods, &off);
    std::vector<Run> runs(4);
    std::vector<std::string> failures(runs.size());
    {
        std::vector<std::jthread> threads;
        for (std::size_t i = 0; i < runs.size(); ++i)
            threads.emplace_back([&, i] {
                try {
                    runs[i] = build(root, mods, &options);
                } catch (const std::exception& e) { failures[i] = e.what(); }
            });
    }
    for (std::size_t i = 0; i < runs.size(); ++i) {
        CHECK(failures[i].empty());
        CHECK(same(reference.result, runs[i].result));
    }
    CHECK(leftovers(cache) == 0);
    auto after = build(root, mods, &options);
    CHECK(same(reference.result, after.result) && after.result.cache.hits == 3 && after.result.cache.rejected == 0);
}
}  // namespace
void uncompressed_large(const fs::path& base) {
    // Shader banks are stored uncompressed above the 24-bit stored length; a replacement that cannot be deflated under
    // it stays uncompressed. Exactly 16 MiB is still cached (the hit path), anything larger is rebuilt each time.
    for (std::size_t size : {std::size_t(0x1000000), std::size_t(0x1000000 + 4096)}) {
        auto root = base / ("uncompressed-" + std::to_string(size));
        Bytes large(size);
        std::uint32_t state = 7;
        for (auto& byte : large) {
            state = state * 1664525u + 1013904223u;
            byte = static_cast<std::uint8_t>(state >> 24);
        }
        auto mods = fixture_game(root, {{"bank.awc", large}});
        backdate(root / "modfiles/bank.awc");
        sandloader::BuildCacheOptions off;
        off.enabled = false;
        auto options = at(root / "cache");
        auto plain = build(root, mods, &off);
        auto cold = build(root, mods, &options);
        auto warm = build(root, mods, &options);
        CHECK(same(plain.result, cold.result) && same(plain.result, warm.result));
        CHECK(warm.result.cache.hits == (size == 0x1000000 ? 1u : 0u));
        write_file(root / "patched.rpf",
                   materialize(sandloader::read_loose(root / "outer.rpf"), warm.result.patches[0]));
        sandloader::ArchiveFile file(root / "patched.rpf");
        auto toc = sandloader::read_toc(file, 0);
        auto index = toc.find("bank.awc");
        CHECK(index);
        CHECK(toc.entries[*index].stored == 0 && toc.entries[*index].encrypted == 0 &&
              toc.entries[*index].size == large.size());
        CHECK(sandloader::read_binary(file, toc, *index) == large);
    }
}
int main() {
    try {
        auto base = fs::current_path() / "build-cache-fixtures";
        key_parameters();
        identical_and_timing(base);
        invalidation(base);
        corruption(base);
        settings_and_location(base);
        concurrent(base);
        uncompressed_large(base);
        std::cout << "Persistent build cache: byte-identical on/off/cold/warm, invalidation, key parameters, "
                     "corruption, settings, concurrency and uncompressed large replacements passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
