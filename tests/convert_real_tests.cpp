// The real SandLoaderConvert.dll (converter/) on synthetic Legacy fixtures written through FiveFury.NET
// (tests/convert-fixtures): an Enhanced build converts each one, every output has the Enhanced RSC7 version and the
// bridge itself reads it back as Enhanced (sl_convert returns unchanged after parsing it), YBN/YMAP/YTYP/YNV/YND convert
// back to the identical Legacy file, Enhanced ones (and a map without entities) are used unchanged, and the ABI edge
// cases hold.
// Usage: sandloader_convert_real_tests <SandLoaderConvert.dll> <fixture directory>. Exits 77 (CTest: skipped) when either
// is missing, i.e. the bridge was not built (./build.ps1 -NoConverter, or no .NET SDK / FiveFury.NET).
#include "fixtures.hpp"
#include "sandloader/convert.hpp"
#include "sandloader/map_data.hpp"
#include <cstring>
#include <iostream>

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(std::string("line ") + std::to_string(__LINE__) + ": " + #x);               \
    } while (false)
namespace fs = sandloader::fs;
using sandloader::Bytes;
namespace {
std::uint32_t u32(const Bytes& bytes, std::size_t at) {
    std::uint32_t value;
    std::memcpy(&value, bytes.data() + at, 4);
    return value;
}
struct Abi {
    sl_convert_abi_fn abi = nullptr;
    sl_convert_fn convert = nullptr;
    sl_convert_free_fn release = nullptr;
    // Status and message of one call; output bytes in out.
    std::int32_t call(std::uint32_t kind, std::uint32_t target, const Bytes& input, Bytes* out, std::string* message,
                      std::uint32_t capacity = 512) const {
        std::uint8_t* data = nullptr;
        std::uint64_t size = 0;
        std::string error(capacity, '\x7f');
        auto status = convert(kind, target, input.data(), input.size(), &data, &size, capacity ? error.data() : nullptr,
                              capacity);
        if (data) {
            if (out) out->assign(data, data + size);
            release(data);
        }
        CHECK(status == SL_CONVERT_CONVERTED ? data != nullptr && size >= 16 : data == nullptr && size == 0);
        if (capacity) {
            auto end = error.find('\0');
            CHECK(end != std::string::npos && end < capacity);
            if (message) *message = error.substr(0, end);
        }
        return status;
    }
};
}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 3)
            throw std::runtime_error(
                "usage: sandloader_convert_real_tests <SandLoaderConvert.dll> <fixture directory>");
        const fs::path dll = fs::absolute(argv[1]), fixtures = fs::absolute(argv[2]);
        if (!fs::is_regular_file(dll) || !fs::is_regular_file(fixtures / "legacy.ydr")) {
            std::cout << "SKIPPED: " << sandloader::trace_path(dll)
                      << " or its fixtures were not built (./build.ps1 builds them when the .NET SDK and FiveFury.NET "
                         "are available)\n";
            return 77;
        }
        auto root = fs::current_path() / "convert-real-fixtures";
        fs::remove_all(root);
        write_test_crypto(root);
        // Stock Enhanced entries (only their table metadata matters); each is replaced by the Legacy fixture.
        const std::vector<std::tuple<std::string, std::string, std::uint32_t, std::uint32_t>> kinds{
            {"anim.ycd", "legacy.ycd", SL_CONVERT_YCD, 46},   {"car.ytd", "legacy.ytd", SL_CONVERT_YTD, 5},
            {"dict.ydd", "legacy.ydd", SL_CONVERT_YDD, 159},  {"frag.yft", "legacy.yft", SL_CONVERT_YFT, 171},
            {"model.ydr", "legacy.ydr", SL_CONVERT_YDR, 159}, {"col.ybn", "legacy.ybn", SL_CONVERT_YBN, 43},
            {"map.ymap", "legacy.ymap", SL_CONVERT_YMAP, 2},  {"nav.ynv", "legacy.ynv", SL_CONVERT_YNV, 2},
            {"path.ynd", "legacy.ynd", SL_CONVERT_YND, 1},    {"types.ytyp", "legacy.ytyp", SL_CONVERT_YTYP, 2}};
        // Same version in both editions: Enhanced files (and a map without entities) the bridge returns unchanged.
        const std::vector<std::tuple<std::string, std::string, std::uint32_t, std::uint32_t>> kept{
            {"ecol.ybn", "enhanced.ybn", SL_CONVERT_YBN, 43},
            {"emap.ymap", "enhanced.ymap", SL_CONVERT_YMAP, 2},
            {"empty.ymap", "legacy-empty.ymap", SL_CONVERT_YMAP, 2},
            {"enav.ynv", "enhanced.ynv", SL_CONVERT_YNV, 2},
            {"epath.ynd", "enhanced.ynd", SL_CONVERT_YND, 1},
            {"etypes.ytyp", "enhanced.ytyp", SL_CONVERT_YTYP, 2}};
        auto all = kinds;
        all.insert(all.end(), kept.begin(), kept.end());
        std::sort(all.begin(), all.end());
        std::vector<std::pair<std::string, Bytes>> files;
        for (const auto& [name, fixture_name, kind, version] : all) {
            Bytes stock(64, 'S');
            const std::array<std::uint32_t, 4> header{0x37435352, version, 0x10000000, 0x10000000};
            std::memcpy(stock.data(), header.data(), 16);
            files.emplace_back(name, stock);
        }
        auto disk = fixture(files);
        write_file(root / "outer.rpf", disk);
        {
            sandloader::ArchiveFile file(root / "outer.rpf");
            auto toc = sandloader::read_toc(file, 0);
            for (std::size_t i = 1; i < toc.entries.size(); ++i) {
                auto& entry = toc.entries[i];
                entry.kind = sandloader::EntryKind::resource;
                entry.stored = 64;
                entry.size = 0;
                entry.system_flags = 0x10000000;
                entry.graphics_flags = 0x10000000;
            }
            auto header = sandloader::encode_toc(toc);
            std::copy(header.begin(), header.end(), disk.begin());
        }
        write_file(root / "outer.rpf", disk);
        Bytes cache(8192);
        cache[0] = 'H';
        cache[1] = 'S';
        cache[2] = 'H';
        cache[3] = 'R';
        cache[16] = 1;
        std::copy_n(disk.begin(), 512, cache.begin() + 64);
        write_file(root / "rpf.cache", cache);
        sandloader::Discovery mods;
        for (const auto& [name, fixture_name, kind, version] : all)
            sandloader::add_override(mods, sandloader::classify(fixtures / fixture_name, "outer.rpf/" + name));
        auto module = root / "module";
        fs::create_directories(module);
        fs::create_directories(sandloader::layout::folder(module));
        fs::copy_file(dll, sandloader::layout::converter(module));
        std::vector<std::string> lines;
        sandloader::Trace trace([&](std::string_view line) { lines.emplace_back(line); });
        auto result = sandloader::build_patches(root, mods, module, true, trace);
        for (const auto& line : result.diagnostics) std::cerr << "diagnostic: " << line << '\n';
        for (const auto& line : result.convert.failures) std::cerr << "failure: " << line << '\n';
        CHECK(result.diagnostics.empty() && result.patches.size() == 1);
        CHECK(result.convert.candidates == 16 && result.convert.converted == 10 && result.convert.unchanged == 6 &&
              result.convert.bridge == "loaded");

        auto module_handle = GetModuleHandleW(sandloader::layout::converter(module).c_str());
        CHECK(module_handle);
        Abi abi{reinterpret_cast<sl_convert_abi_fn>(GetProcAddress(module_handle, "sl_convert_abi")),
                reinterpret_cast<sl_convert_fn>(GetProcAddress(module_handle, "sl_convert")),
                reinterpret_cast<sl_convert_free_fn>(GetProcAddress(module_handle, "sl_convert_free"))};
        CHECK(abi.abi && abi.convert && abi.release && abi.abi() == SL_CONVERT_ABI);

        write_file(root / "observed.rpf", materialize(disk, result.patches[0]));
        sandloader::ArchiveFile file(root / "observed.rpf");
        auto toc = sandloader::read_toc(file, 0);
        for (const auto& [name, fixture_name, kind, version] : kinds) {
            const auto& entry = toc.entries[*toc.find(name)];
            CHECK(entry.kind == sandloader::EntryKind::resource);
            auto bytes = file.read(entry.offset(), static_cast<std::size_t>(entry.length()));
            CHECK(u32(bytes, 0) == 0x37435352 && u32(bytes, 4) == version);
            CHECK(entry.system_flags == u32(bytes, 8) && entry.graphics_flags == u32(bytes, 12));
            CHECK(bytes != sandloader::read_loose(fixtures / fixture_name));
            if (kind == SL_CONVERT_YBN) {
                // Live collision switching classifies the built (converted) member: the same root, children, box and
                // detail class as the Legacy file, only the bound words now Enhanced.
                namespace map_data = sandloader::map_data;
                auto before = map_data::read_bounds(sandloader::read_loose(fixtures / fixture_name)),
                     after = map_data::read_bounds(bytes);
                CHECK(before.edition == map_data::BoundEdition::legacy &&
                      after.edition == map_data::BoundEdition::enhanced);
                CHECK(after.composite() && after.version == 43 && after.children == before.children &&
                      after.detail == before.detail);
                for (int i = 0; i < 3; ++i)
                    CHECK(after.box.min[i] == before.box.min[i] && after.box.max[i] == before.box.max[i]);
                CHECK(map_data::bounds_refusal(after, &before, before.box).empty());
            }
            // FiveFury reads the output and finds it already Enhanced: it parses as Enhanced.
            std::string message;
            CHECK(abi.call(kind, SL_CONVERT_ENHANCED, bytes, nullptr, &message) == SL_CONVERT_UNCHANGED);
            CHECK(message.find("already Enhanced") != std::string::npos);
            // Collisions, navmeshes, paths, maps and catalogs convert losslessly: back to Legacy gives the fixture again.
            std::string round_trip;
            if (kind >= SL_CONVERT_YBN) {
                Bytes legacy_again;
                CHECK(abi.call(kind, SL_CONVERT_LEGACY, bytes, &legacy_again, &message) == SL_CONVERT_CONVERTED);
                CHECK(legacy_again == sandloader::read_loose(fixtures / fixture_name));
                round_trip = ", back to Legacy byte-identical";
            }
            std::cout << "  " << fixture_name << " -> " << name << ": version " << version << ", " << bytes.size()
                      << " bytes, re-read as Enhanced" << round_trip << "\n";
        }
        // Enhanced input is detected and used exactly as it is; a map without entities has no edition-specific layout.
        for (const auto& [name, fixture_name, kind, version] : kept) {
            const auto& entry = toc.entries[*toc.find(name)];
            auto input = sandloader::read_loose(fixtures / fixture_name);
            CHECK(entry.kind == sandloader::EntryKind::resource && u32(input, 4) == version);
            CHECK(file.read(entry.offset(), static_cast<std::size_t>(entry.length())) == input);
            std::string message;
            CHECK(abi.call(kind, SL_CONVERT_ENHANCED, input, nullptr, &message) == SL_CONVERT_UNCHANGED);
            CHECK(message.find(name == "empty.ymap" ? "no edition-specific META struct" : "already Enhanced") !=
                  std::string::npos);
            std::cout << "  " << fixture_name << " -> " << name << ": unchanged (" << message << ")\n";
        }
        // A file that is not the format its extension names is an error (the loader rejects it).
        {
            std::string message;
            auto collision = sandloader::read_loose(fixtures / "legacy.ybn");
            CHECK(abi.call(SL_CONVERT_YND, SL_CONVERT_ENHANCED, collision, nullptr, &message) == SL_CONVERT_ERROR &&
                  !message.empty());
            CHECK(abi.call(SL_CONVERT_YTYP, SL_CONVERT_ENHANCED, collision, nullptr, &message) == SL_CONVERT_ERROR &&
                  !message.empty());
        }
        // Already-Enhanced input, Legacy-target requests, YPT, malformed input and short error buffers.
        std::string message;
        auto enhanced = sandloader::read_loose(fixtures / "enhanced.ydr");
        CHECK(abi.call(SL_CONVERT_YDR, SL_CONVERT_ENHANCED, enhanced, nullptr, &message) == SL_CONVERT_UNCHANGED);
        auto legacy = sandloader::read_loose(fixtures / "legacy.ydr");
        CHECK(abi.call(SL_CONVERT_YDR, SL_CONVERT_LEGACY, legacy, nullptr, &message) == SL_CONVERT_UNCHANGED &&
              message.find("already Legacy") != std::string::npos);
        Bytes back;
        CHECK(abi.call(SL_CONVERT_YDR, SL_CONVERT_LEGACY, enhanced, &back, &message) == SL_CONVERT_CONVERTED &&
              u32(back, 4) == 165);
        CHECK(abi.call(SL_CONVERT_YPT, SL_CONVERT_ENHANCED, legacy, nullptr, &message) == SL_CONVERT_UNCHANGED &&
              message.find("YPT") != std::string::npos);
        Bytes garbage(legacy.begin(), legacy.begin() + 40);
        CHECK(abi.call(SL_CONVERT_YDR, SL_CONVERT_ENHANCED, garbage, nullptr, &message) == SL_CONVERT_ERROR &&
              !message.empty());
        CHECK(abi.call(SL_CONVERT_YTD, SL_CONVERT_ENHANCED, legacy, nullptr, &message) == SL_CONVERT_ERROR &&
              !message.empty());
        CHECK(abi.call(99, SL_CONVERT_ENHANCED, legacy, nullptr, &message) == SL_CONVERT_ERROR);
        CHECK(abi.call(SL_CONVERT_YDR, 7, legacy, nullptr, &message) == SL_CONVERT_ERROR);
        CHECK(abi.call(SL_CONVERT_YDR, SL_CONVERT_ENHANCED, garbage, nullptr, &message, 8) == SL_CONVERT_ERROR &&
              message.size() <= 7);
        CHECK(abi.call(SL_CONVERT_YDR, SL_CONVERT_ENHANCED, garbage, nullptr, nullptr, 0) == SL_CONVERT_ERROR);
        CHECK(abi.convert(SL_CONVERT_YDR, SL_CONVERT_ENHANCED, legacy.data(), legacy.size(), nullptr, nullptr, nullptr,
                          0) == SL_CONVERT_ERROR);
        abi.release(nullptr);

        // Warm launch: every outcome comes from the persistent cache.
        auto again = sandloader::build_patches(root, mods, module, true, trace);
        CHECK(again.diagnostics.empty() && again.convert.cached == 10 && again.convert.unchanged == 6 &&
              again.convert.converted == 0);
        CHECK(materialize(disk, again.patches[0]) == materialize(disk, result.patches[0]));
        std::cout << "real bridge: " << fs::file_size(dll) << " bytes, ABI " << SL_CONVERT_ABI
                  << "; Legacy YTD/YDR/YDD/YFT/YCD/YBN/YMAP/YTYP/YNV/YND converted and re-read as Enhanced in "
                  << result.convert.bridge_us / 1000 << " ms\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
