// Legacy -> Enhanced conversion through the hermetic fake bridge (tests/fake_convert.cpp): archive entry replacements and
// additions, failure isolation, cache hits without calling the bridge, the setting, a missing bridge, an ABI mismatch,
// a faulting bridge, collisions/maps/navmeshes/paths (same version in both editions) and loose DLC packs.
// Usage: sandloader_convert_tests <fake SandLoaderConvert.dll> <ABI-mismatch fake>
#include "fixtures.hpp"
#include "sandloader/convert.hpp"
#include "sandloader/crypto.hpp"
#include "sandloader/loose_dlc.hpp"
#include <cstring>
#include <iostream>
#include <map>

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(std::string("line ") + std::to_string(__LINE__) + ": " + #x);               \
    } while (false)
namespace fs = sandloader::fs;
using sandloader::Bytes;
namespace {
fs::path fake_dll, mismatched_dll;
std::uint32_t u32(const Bytes& bytes, std::size_t at) {
    std::uint32_t value;
    std::memcpy(&value, bytes.data() + at, 4);
    return value;
}
Bytes text(std::string_view value) { return Bytes(value.begin(), value.end()); }
// RSC7 file: magic, version, system/graphics flags, then body.
Bytes resource(std::uint32_t version, std::string_view body) {
    Bytes bytes(16);
    for (auto [at, value] : {std::pair{0u, 0x37435352u}, {4u, version}, {8u, 0x10000123u}, {12u, 0x20000456u}})
        for (unsigned i = 0; i < 4; ++i) bytes[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
    bytes.insert(bytes.end(), body.begin(), body.end());
    return bytes;
}
// What the fake bridge makes of a file for the Enhanced target.
Bytes faked(Bytes input, std::uint32_t version) {
    for (std::size_t i = 16; i < input.size(); ++i) input[i] ^= 0x20;
    std::memcpy(input.data() + 4, &version, 4);
    input.insert(input.end(), {'+', 'f', 'a', 'k', 'e'});
    return input;
}
std::vector<std::string> lines;
sandloader::Trace tracer() {
    lines.clear();
    return sandloader::Trace([](std::string_view line) { lines.emplace_back(line); });
}
std::size_t logged(std::string_view needle) {
    return static_cast<std::size_t>(std::count_if(
        lines.begin(), lines.end(), [&](const auto& line) { return line.find(needle) != std::string::npos; }));
}
int calls(const fs::path& dll) {
    auto module = GetModuleHandleW(fs::absolute(dll).c_str());
    if (!module) return 0;
    auto function = reinterpret_cast<int(__cdecl*)()>(GetProcAddress(module, "fake_convert_calls"));
    return function ? function() : -1;
}
fs::path module_dir(const fs::path& root, std::string_view name, const fs::path* dll, std::string_view ini = {}) {
    auto directory = root / "modules" / std::string(name);
    fs::create_directories(directory);
    // Where the loader looks: SandLoader/SandLoaderConvert.dll beside SandLoader.ini.
    if (dll) {
        fs::create_directories(sandloader::layout::folder(directory));
        fs::copy_file(*dll, sandloader::layout::converter(directory), fs::copy_options::overwrite_existing);
    }
    if (!ini.empty()) write_file(directory / "SandLoader.ini", text(ini));
    return directory;
}

// ---- stock game: an OPEN outer.rpf whose resources are already Enhanced, and an rpf.cache holding its table ----------
struct Stock {
    Bytes disk;
    std::vector<std::pair<std::string, Bytes>> resources;
};
Stock stock_game(const fs::path& root) {
    write_test_crypto(root);
    write_file(root / "GTA5_Enhanced.exe", {});
    Stock stock;
    stock.resources = {{"anim.ycd", resource(46, "Estock")},        {"body.ydr", resource(159, "stock body")},
                       {"car.ytd", resource(5, "stock car")},       {"fx.ypt", resource(71, "stock fx")},
                       {"wheel.yft", resource(171, "stock wheel")}, {"zbig.yft", resource(171, "stock big")}};
    auto files = stock.resources;
    files.emplace_back("zkeep.bin", Bytes{'K'});
    stock.disk = fixture(files);
    write_file(root / "outer.rpf", stock.disk);
    sandloader::ArchiveFile file(root / "outer.rpf");
    auto toc = sandloader::read_toc(file, 0);
    for (const auto& [name, bytes] : stock.resources) {
        auto& entry = toc.entries[*toc.find(name)];
        entry.kind = sandloader::EntryKind::resource;
        entry.stored = static_cast<std::uint32_t>(bytes.size());
        entry.size = 0;
        entry.system_flags = u32(bytes, 8);
        entry.graphics_flags = u32(bytes, 12);
    }
    auto header = sandloader::encode_toc(toc);
    std::copy(header.begin(), header.end(), stock.disk.begin());
    write_file(root / "outer.rpf", stock.disk);
    Bytes cache(16384);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    cache[16] = 1;
    std::copy_n(stock.disk.begin(), 512, cache.begin() + 64);
    write_file(root / "rpf.cache", cache);
    return stock;
}
struct Mods {
    sandloader::Discovery discovery;
    std::map<std::string, Bytes> files;
};
Mods legacy_mods(const fs::path& root) {
    Mods mods;
    auto add = [&](std::string name, Bytes bytes) {
        auto path = root / "mod-files" / name;
        write_file(path, bytes);
        mods.files[name] = bytes;
        sandloader::add_override(mods.discovery, sandloader::classify(path, "outer.rpf/" + name));
    };
    add("car.ytd", resource(13, "legacy car"));          // converted
    add("body.ydr", resource(165, "FAIL legacy body"));  // the bridge fails: rejected, nothing else affected
    add("wheel.yft", resource(171, "enhanced wheel"));   // already Enhanced: never handed to the bridge
    add("anim.ycd", resource(46, "Eanim"));              // the bridge reads it as Enhanced: used as it is
    add("fx.ypt", resource(68, "legacy fx"));            // the bridge cannot convert YPT: rejected
    add("zbig.yft", resource(162, "OVERSIZE"));          // converted output too large: rejected
    add("new.ydd", resource(165, "legacy addition"));    // converted addition
    return mods;
}
// Entry payload of the patched archive as the game would read it through rpf.cache (additions live in the cached table).
std::optional<Bytes> entry(const fs::path& root, const Stock& stock, const sandloader::BuildResult& result,
                           std::string_view name) {
    CHECK(result.patches.size() == 1);
    write_file(root / "observed.rpf", materialize(stock.disk, result.patches[0]));
    sandloader::ArchiveFile file(root / "observed.rpf");
    auto toc = sandloader::read_toc(file, 0);
    if (!result.patched_cache.empty()) {
        auto cache = sandloader::read_loose(result.patched_cache);
        write_file(root / "cached-table.rpf", Bytes(cache.begin() + 64, cache.end()));
        sandloader::ArchiveFile table(root / "cached-table.rpf");
        auto cached = sandloader::read_toc(table, 0);
        toc.entries = cached.entries;
        toc.names = cached.names;
    }
    auto index = toc.find(name);
    if (!index) return std::nullopt;
    const auto& found = toc.entries[*index];
    CHECK(found.kind == sandloader::EntryKind::resource);
    auto bytes = file.read(found.offset(), static_cast<std::size_t>(found.length()));
    CHECK(found.system_flags == u32(bytes, 8) && found.graphics_flags == u32(bytes, 12));
    return bytes;
}
bool rejected(const sandloader::BuildResult& result, std::string_view name, std::string_view why) {
    return std::any_of(result.diagnostics.begin(), result.diagnostics.end(), [&](const auto& line) {
        return line.starts_with("outer.rpf/" + std::string(name) + ": ") && line.find(why) != std::string::npos;
    });
}

void archive_entries(const fs::path& root) {
    auto stock = stock_game(root);
    auto mods = legacy_mods(root);
    const auto& files = mods.files;
    auto a = module_dir(root, "a", &fake_dll);
    auto first = sandloader::build_patches(root, mods.discovery, a, true, tracer());
    for (const auto& line : first.diagnostics) std::cout << "  diagnostic: " << line << '\n';
    CHECK(calls(sandloader::layout::converter(a)) == 6);
    CHECK(first.convert.candidates == 6 && first.convert.converted == 2 && first.convert.unchanged == 1 &&
          first.convert.failed == 3);
    CHECK(first.convert.cached == 0 && first.convert.bridge == "loaded" && first.convert.failures.size() == 3);
    CHECK(first.diagnostics.size() == 3 && first.failed_archives.empty());
    CHECK(rejected(first, "body.ydr", "fake failure requested by the fixture"));
    CHECK(rejected(first, "fx.ypt", "not converted: fake: YPT is not supported"));
    CHECK(rejected(first, "zbig.yft", "beyond the 16 MiB"));
    CHECK(logged("SL106 CONVERT converted path=outer.rpf/car.ytd kind=ytd to_version=5") == 1 &&
          logged("SL106 CONVERT") == 2);
    CHECK(logged("WARN SL196 CONVERT failed path=outer.rpf/body.ydr") == 1 && logged("WARN SL196") == 3);
    CHECK(logged("SL107 CONVERT files=6 converted=2 cached=0 unchanged=1 failed=3 unavailable=0 bridge=loaded") == 1);
    CHECK(entry(root, stock, first, "car.ytd") == faked(files.at("car.ytd"), 5));
    CHECK(entry(root, stock, first, "new.ydd") == faked(files.at("new.ydd"), 159));
    CHECK(entry(root, stock, first, "wheel.yft") == files.at("wheel.yft"));
    CHECK(entry(root, stock, first, "anim.ycd") == files.at("anim.ycd"));
    CHECK(entry(root, stock, first, "body.ydr") == stock.resources[1].second);
    CHECK(entry(root, stock, first, "fx.ypt") == stock.resources[3].second);
    const auto converted_patch = materialize(stock.disk, first.patches[0]);

    // Warm launch: every outcome, failures included, comes from the persistent cache; the bridge is not called.
    auto second = sandloader::build_patches(root, mods.discovery, a, true, tracer());
    CHECK(calls(sandloader::layout::converter(a)) == 6);
    CHECK(second.convert.cached == 2 && second.convert.converted == 0 && second.convert.unchanged == 1 &&
          second.convert.failed == 3);
    CHECK(second.diagnostics == first.diagnostics && materialize(stock.disk, second.patches[0]) == converted_patch);
    CHECK(logged("bridge=unused") == 1 && logged("SL106") == 0 && logged("WARN SL196") == 3 && logged("(cached)") == 4);
    // A changed mod file is converted again.
    write_file(root / "mod-files/car.ytd", resource(13, "legacy car v2"));
    auto changed = sandloader::build_patches(root, mods.discovery, a, true, tracer());
    CHECK(calls(sandloader::layout::converter(a)) == 7 && changed.convert.converted == 1 &&
          changed.convert.cached == 1);
    CHECK(entry(root, stock, changed, "car.ytd") == faked(resource(13, "legacy car v2"), 5));
    write_file(root / "mod-files/car.ytd", files.at("car.ytd"));

    // [Cache] Persistent=0: converted on every launch, same output.
    auto uncached = module_dir(root, "uncached", &fake_dll, "[Cache]\nPersistent=0\n");
    for (int run = 1; run <= 2; ++run) {
        auto result = sandloader::build_patches(root, mods.discovery, uncached, true, tracer());
        CHECK(calls(sandloader::layout::converter(uncached)) == 6 * run && result.convert.converted == 2);
        CHECK(materialize(stock.disk, result.patches[0]) == converted_patch);
    }

    // Without conversion (no bridge configured at all) the Legacy files are rejected: the behaviour before conversion.
    sandloader::BuildCacheOptions none;
    none.directory = root / "none-cache";
    auto baseline = sandloader::build_patches(root, mods.discovery, module_dir(root, "baseline", nullptr), true,
                                              tracer(), {}, &none);
    CHECK(baseline.diagnostics.size() == 6 &&
          logged("WARN SL197 CONVERT bridge missing: no SandLoaderConvert.dll configured") == 1);
    for (auto name : {"car.ytd", "body.ydr", "anim.ycd", "fx.ypt", "zbig.yft", "new.ydd"})
        CHECK(rejected(baseline, name, "needs conversion"));
    CHECK(entry(root, stock, baseline, "wheel.yft") == files.at("wheel.yft") &&
          !entry(root, stock, baseline, "new.ydd"));
    const auto baseline_patch = materialize(stock.disk, baseline.patches[0]);
    // A missing DLL beside the ASI: identical result, one SL197 line.
    auto absent = sandloader::build_patches(root, mods.discovery, module_dir(root, "absent", nullptr), true, tracer());
    CHECK(absent.diagnostics.size() == 6 && materialize(stock.disk, absent.patches[0]) == baseline_patch);
    CHECK(logged("WARN SL197 CONVERT bridge missing:") == 1 &&
          logged("SandLoaderConvert.dll not found: Legacy resources") == 1 && absent.convert.unavailable == 6);
    CHECK(rejected(absent, "car.ytd", "SandLoaderConvert.dll is not installed"));
    // The bridge where releases before the SandLoader folder had it (beside the ASI) is no longer loaded.
    auto old_place = module_dir(root, "old-place", nullptr);
    fs::copy_file(fake_dll, old_place / sandloader::converter_file_name);
    auto moved = sandloader::build_patches(root, mods.discovery, old_place, true, tracer());
    CHECK(moved.diagnostics.size() == 6 && materialize(stock.disk, moved.patches[0]) == baseline_patch &&
          moved.convert.unavailable == 6);
    CHECK(logged("WARN SL197 CONVERT bridge missing:") == 1 && calls(old_place / sandloader::converter_file_name) == 0);
    CHECK(logged("WARN SL197 CONVERT bridge missing: " +
                 sandloader::trace_path(sandloader::layout::converter(old_place)) + " not found") == 1);
    // [Loader] ConvertLegacyAssets=0: the bridge is present but never loaded.
    auto off = module_dir(root, "off", &fake_dll, "[Loader]\nConvertLegacyAssets=0\n");
    auto disabled = sandloader::build_patches(root, mods.discovery, off, true, tracer());
    CHECK(calls(sandloader::layout::converter(off)) == 0 &&
          !GetModuleHandleW(sandloader::layout::converter(off).c_str()));
    CHECK(disabled.diagnostics.size() == 6 && materialize(stock.disk, disabled.patches[0]) == baseline_patch);
    CHECK(rejected(disabled, "car.ytd", "ConvertLegacyAssets=0") && logged("bridge=disabled") == 1 &&
          logged("SL197") == 0);
    // Legacy target: nothing is converted (only Legacy -> Enhanced is in scope), the bridge stays unloaded.
    auto legacy_mode =
        sandloader::build_patches(root, mods.discovery, module_dir(root, "legacy", &fake_dll), false, tracer());
    CHECK(legacy_mode.convert.candidates == 0 && logged("SL107") == 0 &&
          calls(sandloader::layout::converter(root / "modules/legacy")) == 0);
    // A bridge with another ABI is rejected before sl_convert is called (the mismatched fake aborts if it is).
    auto mismatch =
        sandloader::build_patches(root, mods.discovery, module_dir(root, "mismatch", &mismatched_dll), true, tracer());
    CHECK(mismatch.diagnostics.size() == 6 && materialize(stock.disk, mismatch.patches[0]) == baseline_patch);
    CHECK(logged("WARN SL197 CONVERT bridge SandLoaderConvert.dll has ABI 99 but this SandLoader needs ABI 2") == 1);
    CHECK(rejected(mismatch, "car.ytd", "has ABI 99"));
}

// A fault inside the bridge fails that file and disables the bridge for the process; the build (and game) go on.
void faulting_bridge(const fs::path& root) {
    auto stock = stock_game(root);
    sandloader::Discovery mods;
    write_file(root / "mod-files/body.ydr", resource(165, "CRASH"));
    sandloader::add_override(mods, sandloader::classify(root / "mod-files/body.ydr", "outer.rpf/body.ydr"));
    write_file(root / "mod-files/car.ytd", resource(13, "legacy car"));
    sandloader::add_override(mods, sandloader::classify(root / "mod-files/car.ytd", "outer.rpf/car.ytd"));
    write_file(root / "mod-files/zkeep.bin", {'N'});
    sandloader::add_override(mods, sandloader::classify(root / "mod-files/zkeep.bin", "outer.rpf/zkeep.bin"));
    auto crash = module_dir(root, "crash", &fake_dll);
    auto result = sandloader::build_patches(root, mods, crash, true, tracer());
    CHECK(logged("WARN SL197 CONVERT bridge SandLoaderConvert.dll faulted (exception 0xc0000005) while converting "
                 "outer.rpf/body.ydr") == 1);
    CHECK(result.diagnostics.size() == 2 && rejected(result, "body.ydr", "faulted") &&
          rejected(result, "car.ytd", "faulted"));
    CHECK(result.convert.unavailable == 2 && calls(sandloader::layout::converter(crash)) == 1);
    // The binary edit beside them is still applied.
    write_file(root / "observed.rpf", materialize(stock.disk, result.patches[0]));
    sandloader::ArchiveFile file(root / "observed.rpf");
    auto toc = sandloader::read_toc(file, 0);
    CHECK(sandloader::read_binary(file, toc, *toc.find("zkeep.bin")) == Bytes{'N'});
}

// Collisions, maps, navmeshes and paths have one RSC7 version in both editions (YBN 43, YMAP/YTYP/YNV 2, YND 1). Legacy
// builds use them as they are (they used to be rejected on both editions); Enhanced builds hand every one to the bridge,
// which converts Legacy files and leaves Enhanced ones unchanged, in replaced entries, additions and nested archives.
// Without a bridge (or with the setting off) they are used as they are; a failed conversion rejects the file.
void shared_version_kinds(const fs::path& root) {
    write_test_crypto(root);
    write_file(root / "GTA5_Enhanced.exe", {});
    auto mark = [](Bytes& disk, const std::vector<std::pair<std::string, Bytes>>& resources, const fs::path& scratch) {
        write_file(scratch, disk);
        sandloader::ArchiveFile file(scratch);
        auto toc = sandloader::read_toc(file, 0);
        for (const auto& [name, bytes] : resources) {
            auto& entry = toc.entries[*toc.find(name)];
            entry.kind = sandloader::EntryKind::resource;
            entry.stored = static_cast<std::uint32_t>(bytes.size());
            entry.size = 0;
            entry.system_flags = u32(bytes, 8);
            entry.graphics_flags = u32(bytes, 12);
        }
        auto header = sandloader::encode_toc(toc);
        std::copy(header.begin(), header.end(), disk.begin());
    };
    const std::vector<std::pair<std::string, Bytes>> inner_resources{{"deep.ybn", resource(43, "Estock deep")}};
    auto inner = fixture(inner_resources);
    mark(inner, inner_resources, root / "scratch-inner.rpf");
    const std::vector<std::pair<std::string, Bytes>> resources{{"col.ybn", resource(43, "Estock col")},
                                                               {"map.ymap", resource(2, "Estock map")},
                                                               {"nav.ynv", resource(2, "Estock nav")},
                                                               {"path.ynd", resource(1, "Estock path")},
                                                               {"types.ytyp", resource(2, "Estock types")}};
    auto files = resources;
    files.emplace(files.begin(), "inner.rpf", inner);
    auto disk = fixture(files);
    mark(disk, resources, root / "scratch-outer.rpf");
    write_file(root / "outer.rpf", disk);
    Bytes cache(16384);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    cache[16] = 1;
    std::copy_n(disk.begin(), 512, cache.begin() + 64);
    std::copy_n(inner.begin(), 512, cache.begin() + 4096);
    write_file(root / "rpf.cache", cache);
    Mods mods;
    auto add = [&](std::string inner_path, Bytes bytes) {
        auto path = root / "mod-files" / inner_path;
        write_file(path, bytes);
        mods.files[inner_path] = bytes;
        sandloader::add_override(mods.discovery, sandloader::classify(path, "outer.rpf/" + inner_path));
    };
    add("col.ybn", resource(43, "legacy col"));              // converted
    add("map.ymap", resource(2, "legacy map"));              // converted
    add("types.ytyp", resource(2, "Eenhanced types"));       // the bridge reads it as Enhanced: used as it is
    add("nav.ynv", resource(2, "FAIL legacy nav"));          // the bridge fails: rejected, stock kept
    add("path.ynd", resource(1, "legacy path"));             // converted
    add("new.ynd", resource(1, "legacy new path"));          // converted addition
    add("new.ymap", resource(2, "Enew map"));                // unchanged addition
    add("bad.ymap", resource(2, "FAIL legacy bad map"));     // the bridge fails: a map keeps its original file
    add("inner.rpf/deep.ybn", resource(43, "legacy deep"));  // converted, nested archive
    const auto& bytes = mods.files;
    const Stock stock{disk, resources};
    auto nested = [&](const sandloader::BuildResult& result) {
        CHECK(result.patches.size() == 1);
        write_file(root / "observed-nested.rpf", materialize(disk, result.patches[0]));
        sandloader::ArchiveFile file(root / "observed-nested.rpf");
        auto toc = sandloader::read_toc(file, 0);
        const auto& child = toc.entries[*toc.find("inner.rpf")];
        auto child_toc = sandloader::read_toc(file, child.offset());
        const auto& member = child_toc.entries[*child_toc.find("deep.ybn")];
        CHECK(member.kind == sandloader::EntryKind::resource);
        return file.read(child.offset() + member.offset(), static_cast<std::size_t>(member.length()));
    };
    auto stock_of = [&](std::string_view name) {
        return std::find_if(resources.begin(), resources.end(), [&](const auto& item) { return item.first == name; })
            ->second;
    };

    // Legacy target: every file is used as it is, with no bridge involved.
    auto legacy = module_dir(root, "legacy", &fake_dll);
    auto legacy_result = sandloader::build_patches(root, mods.discovery, legacy, false, tracer());
    for (const auto& line : legacy_result.diagnostics) std::cout << "  legacy diagnostic: " << line << '\n';
    CHECK(legacy_result.diagnostics.empty() && legacy_result.failed_archives.empty() &&
          legacy_result.convert.candidates == 0);
    CHECK(calls(sandloader::layout::converter(legacy)) == 0 && logged("SL107") == 0);
    for (auto name : {"col.ybn", "map.ymap", "types.ytyp", "nav.ynv", "path.ynd", "new.ynd", "new.ymap", "bad.ymap"})
        CHECK(entry(root, stock, legacy_result, name) == bytes.at(name));
    CHECK(nested(legacy_result) == bytes.at("inner.rpf/deep.ybn"));

    // Enhanced with the bridge: converted, unchanged and failed files side by side.
    auto a = module_dir(root, "a", &fake_dll);
    auto first = sandloader::build_patches(root, mods.discovery, a, true, tracer());
    for (const auto& line : first.diagnostics) std::cout << "  diagnostic: " << line << '\n';
    CHECK(calls(sandloader::layout::converter(a)) == 9);
    CHECK(first.convert.candidates == 9 && first.convert.converted == 5 && first.convert.unchanged == 2 &&
          first.convert.failed == 2);
    CHECK(first.diagnostics.size() == 1 &&
          rejected(first, "nav.ynv", "could not be converted for Enhanced: fake failure"));
    CHECK(logged("SL106 CONVERT converted path=outer.rpf/col.ybn kind=ybn to_version=43") == 1 && logged("SL106") == 5);
    CHECK(logged("kind=ymap to_version=2") == 1 && logged("kind=ynd to_version=1") == 2);
    CHECK(logged("WARN SL196 CONVERT failed path=outer.rpf/nav.ynv kind=ynv") == 1);
    CHECK(logged("WARN SL196 CONVERT failed path=outer.rpf/bad.ymap kind=ymap") == 1 &&
          logged("the original file is used unconverted") == 1);
    CHECK(entry(root, stock, first, "bad.ymap") == bytes.at("bad.ymap"));
    CHECK(entry(root, stock, first, "col.ybn") == faked(bytes.at("col.ybn"), 43));
    CHECK(entry(root, stock, first, "map.ymap") == faked(bytes.at("map.ymap"), 2));
    CHECK(entry(root, stock, first, "path.ynd") == faked(bytes.at("path.ynd"), 1));
    CHECK(entry(root, stock, first, "new.ynd") == faked(bytes.at("new.ynd"), 1));
    CHECK(entry(root, stock, first, "types.ytyp") == bytes.at("types.ytyp") &&
          entry(root, stock, first, "new.ymap") == bytes.at("new.ymap"));
    CHECK(entry(root, stock, first, "nav.ynv") == stock_of("nav.ynv"));
    CHECK(nested(first) == faked(bytes.at("inner.rpf/deep.ybn"), 43));
    const auto converted_patch = materialize(disk, first.patches[0]);

    // Warm launch: every outcome comes from the cache, the failure included.
    auto second = sandloader::build_patches(root, mods.discovery, a, true, tracer());
    CHECK(calls(sandloader::layout::converter(a)) == 9 && second.convert.cached == 5 && second.convert.unchanged == 2 &&
          second.convert.failed == 2);
    CHECK(second.diagnostics == first.diagnostics && materialize(disk, second.patches[0]) == converted_patch &&
          logged("bridge=unused") == 1);

    // No bridge: used as they are (the bridge would have failed nav.ynv, but nothing can tell), one SL197 line.
    auto unconverted =
        sandloader::build_patches(root, mods.discovery, module_dir(root, "absent", nullptr), true, tracer());
    for (const auto& line : unconverted.diagnostics) std::cout << "  absent diagnostic: " << line << '\n';
    CHECK(unconverted.diagnostics.empty() && unconverted.convert.unavailable == 9 &&
          unconverted.convert.converted == 0);
    CHECK(logged("WARN SL197 CONVERT bridge missing:") == 1);
    CHECK(logged("collisions, maps, navmeshes and paths (YBN/YMAP/YTYP/YNV/YND) are used as they are") == 1);
    for (auto name : {"col.ybn", "map.ymap", "types.ytyp", "nav.ynv", "path.ynd", "new.ynd", "new.ymap", "bad.ymap"})
        CHECK(entry(root, stock, unconverted, name) == bytes.at(name));
    CHECK(nested(unconverted) == bytes.at("inner.rpf/deep.ybn"));
    const auto unconverted_patch = materialize(disk, unconverted.patches[0]);
    // ConvertLegacyAssets=0: the same, with the bridge present but never loaded and no SL197.
    auto off = module_dir(root, "off", &fake_dll, "[Loader]\nConvertLegacyAssets=0\n");
    auto disabled = sandloader::build_patches(root, mods.discovery, off, true, tracer());
    CHECK(disabled.diagnostics.empty() && calls(sandloader::layout::converter(off)) == 0 && logged("SL197") == 0 &&
          logged("bridge=disabled") == 1);
    CHECK(materialize(disk, disabled.patches[0]) == unconverted_patch);
}

// The game folder of the unpacked DLC tests: NG material, an Enhanced executable and update.rpf with its cached table.
void loose_game(const fs::path& root) {
    fs::create_directories(root / "SandLoader.keys");
    for (auto name : {"aes.bin", "ng-decrypt.bin", "ng-encrypt.bin"})
        fs::copy_file(fs::current_path() / "crypto-fixtures/SandLoader.keys" / name, root / "SandLoader.keys" / name,
                      fs::copy_options::overwrite_existing);
    write_file(root / "GTA5_Enhanced.exe", {});
    write_file(root / "update/update.rpf",
               update_fixture("<Paths>\n</Paths>", "<PoolName>FragmentStore</PoolName><PoolSize value=\"1\"/>"));
    auto update = sandloader::read_loose(root / "update/update.rpf");
    Bytes cache(8192);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    cache[16] = 1;
    std::copy_n(update.begin(), 512, cache.begin() + 64);
    write_file(root / "rpf.cache", cache);
}
// Members (resource entries) of the nested archive x64/<nested_name> of a generated pack.
std::map<std::string, Bytes> pack_members(const fs::path& root, const fs::path& path, std::string_view nested_name,
                                          std::initializer_list<std::string_view> names) {
    auto crypto = sandloader::Crypto::load(root / "SandLoader.keys");
    sandloader::ArchiveFile file(path);
    auto outer = sandloader::read_toc(file, 0, &crypto, "dlc.rpf", file.size());
    auto nested_index = *outer.find("x64/" + std::string(nested_name));
    auto base = outer.entries[nested_index].offset();
    auto nested =
        sandloader::read_toc(file, base, &crypto, std::string(nested_name), outer.entries[nested_index].length());
    std::map<std::string, Bytes> members;
    for (auto name : names) {
        const auto& member = nested.entries[*nested.find(name)];
        CHECK(member.kind == sandloader::EntryKind::resource);
        auto& bytes = members[std::string(name)];
        bytes = file.read(base + member.offset(), static_cast<std::size_t>(member.length()));
        CHECK(member.system_flags == u32(bytes, 8) && member.graphics_flags == u32(bytes, 12));
    }
    return members;
}

// Unpacked DLC packs with collisions, maps and navmeshes: a converted member, a failed one skipping only its pack, and
// without a bridge every pack built with the files as they are.
void loose_dlc_shared(const fs::path& root) {
    loose_game(root);
    auto mods = root / "SandLoader/mods";
    const auto col = resource(43, "legacy pack col"), map = resource(2, "Epack map"),
               nav = resource(2, "FAIL pack nav");
    for (auto pack : {"maps", "navs"}) {
        auto folder = mods / (std::string(pack) + "/update/x64/dlcpacks/" + pack + "/dlc.rpf");
        write_file(mods / pack / "mod.json", text("{}"));
        write_file(folder / "setup2.xml",
                   text(std::string("<SSetupData><deviceName>dlc_") + pack + "</deviceName></SSetupData>"));
        write_file(folder / "content.xml",
                   text("<CDataFileMgr__ContentsOfDataFileXml></CDataFileMgr__ContentsOfDataFileXml>"));
        write_file(folder / "x64/levels.rpf/col.ybn", col);
        write_file(folder / "x64/levels.rpf/map.ymap", map);
        if (std::string_view(pack) == "navs") write_file(folder / "x64/levels.rpf/nav.ynv", nav);
    }
    auto found = sandloader::discover(mods);
    CHECK(found.loose_dlc.size() == 2);
    auto result = sandloader::build_patches(root, found, module_dir(root, "loose-shared", &fake_dll), true, tracer());
    CHECK(result.loose_dlc.size() == 1 && result.loose_dlc.contains("update/x64/dlcpacks/maps/dlc.rpf"));
    CHECK(result.loose_dlc_failures.size() == 1 &&
          result.loose_dlc_failures[0].find("nav.ynv: Legacy resource was not converted: fake failure") !=
              std::string::npos);
    auto members = pack_members(root, result.loose_dlc.at("update/x64/dlcpacks/maps/dlc.rpf"), "levels.rpf",
                                {"col.ybn", "map.ymap"});
    CHECK(members.at("col.ybn") == faked(col, 43) && members.at("map.ymap") == map);
    // No bridge: both packs are built, every member stored as it is.
    auto bare = sandloader::build_patches(root, found, module_dir(root, "loose-bare", nullptr), true, tracer());
    CHECK(bare.loose_dlc.size() == 2 && bare.loose_dlc_failures.empty() && logged("WARN SL197") == 1);
    auto kept = pack_members(root, bare.loose_dlc.at("update/x64/dlcpacks/navs/dlc.rpf"), "levels.rpf",
                             {"col.ybn", "map.ymap", "nav.ynv"});
    CHECK(kept.at("col.ybn") == col && kept.at("map.ymap") == map && kept.at("nav.ynv") == nav);
}

// Unpacked DLC packs: Legacy members are converted into the generated archive; a failed member skips only its pack.
void loose_dlc(const fs::path& root) {
    loose_game(root);
    auto mods = root / "SandLoader/mods";
    const auto car = resource(13, "legacy pack car"), anim = resource(46, "Epack anim"),
               broken = resource(165, "FAIL pack body");
    for (auto pack : {"good", "bad"}) {
        auto folder = mods / (std::string(pack) + "/update/x64/dlcpacks/" + pack + "/dlc.rpf");
        write_file(mods / pack / "mod.json", text("{}"));
        write_file(folder / "setup2.xml",
                   text(std::string("<SSetupData><deviceName>dlc_") + pack + "</deviceName></SSetupData>"));
        write_file(folder / "content.xml",
                   text("<CDataFileMgr__ContentsOfDataFileXml></CDataFileMgr__ContentsOfDataFileXml>"));
        write_file(folder / "x64/vehicles.rpf/car.ytd", car);
        write_file(folder / "x64/vehicles.rpf/anim.ycd", anim);
        if (std::string_view(pack) == "bad") write_file(folder / "x64/vehicles.rpf/body.ydr", broken);
    }
    auto found = sandloader::discover(mods);
    CHECK(found.loose_dlc.size() == 2);
    auto module = module_dir(root, "loose", &fake_dll);
    auto result = sandloader::build_patches(root, found, module, true, tracer());
    const auto dll = sandloader::layout::converter(module);
    CHECK(result.loose_dlc.size() == 1 && result.loose_dlc.contains("update/x64/dlcpacks/good/dlc.rpf"));
    CHECK(result.loose_dlc_failures.size() == 1 &&
          result.loose_dlc_failures[0].find("body.ydr: Legacy resource was not converted: fake failure") !=
              std::string::npos);
    CHECK(logged("WARN SL195 LOOSE DLC pack=bad") == 1 && logged("SL105 LOOSE DLC ready pack=good") == 1);
    auto read_pack = [&](const fs::path& path) {
        return pack_members(root, path, "vehicles.rpf", {"car.ytd", "anim.ycd"});
    };
    auto members = read_pack(result.loose_dlc.at("update/x64/dlcpacks/good/dlc.rpf"));
    CHECK(members.at("car.ytd") == faked(car, 5) && members.at("anim.ycd") == anim);
    const int after_first = calls(dll);
    // car (good), body (bad, fails and stops that pack) and one anim.ycd: both packs hold the same YCD, so one is a cache hit.
    CHECK(after_first == 3);
    // Warm launch: the good pack is reused (no conversion at all), the bad one fails again from the cache.
    auto again = sandloader::build_patches(root, found, module, true, tracer());
    CHECK(calls(dll) == after_first && logged("pack=good") >= 1 && logged("reused=true") == 1);
    CHECK(again.loose_dlc_failures.size() == 1 && again.convert.converted == 0);
    CHECK(read_pack(again.loose_dlc.at("update/x64/dlcpacks/good/dlc.rpf")).at("car.ytd") == faked(car, 5));
    // Conversion off: the good pack's Legacy texture is not converted any more, so that pack is skipped as before.
    write_file(module / "SandLoader.ini", text("[Loader]\nConvertLegacyAssets=0\n"));
    auto off = sandloader::build_patches(root, found, module, true, tracer());
    CHECK(off.loose_dlc.empty() && off.loose_dlc_failures.size() == 2 && calls(dll) == after_first);
}
}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 3)
            throw std::runtime_error("usage: sandloader_convert_tests <fake bridge> <ABI-mismatch fake bridge>");
        fake_dll = fs::absolute(argv[1]);
        mismatched_dll = fs::absolute(argv[2]);
        // Under the build directory: the bridge copies stay loaded (and locked) until this process exits.
        auto root = fs::current_path() / "convert-test-fixtures";
        fs::remove_all(root);
        archive_entries(root / "archive");
        faulting_bridge(root / "fault");
        shared_version_kinds(root / "shared");
        loose_dlc(root / "loose");
        loose_dlc_shared(root / "loose-shared");
        std::cout << "conversion of entries and additions, failure isolation, cache hits, setting, "
                     "missing/ABI-mismatched/faulting bridge, "
                     "YBN/YMAP/YTYP/YNV/YND on both editions (nested, used as they are without a bridge) and loose DLC "
                     "packs passed\n";
    } catch (const std::exception& e) {
        for (const auto& line : lines) std::cerr << "  log: " << line << '\n';
        std::cerr << e.what() << '\n';
        return 1;
    }
}
