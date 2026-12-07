#include "game/native_mounts.cpp"
#include "game/native_package_files.hpp"
#include "fixtures.hpp"
#include "sandloader/package_state.hpp"
#include "nlohmann/json.hpp"
#include <iostream>
#include <random>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
using namespace sandloader;
namespace {
template <class T>
void put(void* where, std::size_t offset, T value) {
    std::memcpy(static_cast<std::uint8_t*>(where) + offset, &value, sizeof(value));
}
struct Pack {
    std::array<std::uint8_t, 200> object{};
    std::string name;
    Pack(Address image, std::string path, std::int32_t offset, Address parent = 0) : name(std::move(path)) {
        put(object.data(), 0, image + 0x2488e90);
        put(object.data(), 88, parent);
        put(object.data(), 96, offset);
        put(object.data(), 136, reinterpret_cast<Address>(name.c_str()));
        put(object.data(), 144, static_cast<std::uint16_t>(name.size()));
        put(object.data(), 146, static_cast<std::uint16_t>(name.size() + 1));
    }
    Address address() const { return reinterpret_cast<Address>(object.data()); }
};
struct Relative {
    std::array<std::uint8_t, 280> object{};
    Relative(Address image, Address parent, std::string_view path, std::int32_t offset) {
        CHECK(path.size() < 256);
        put(object.data(), 0, image + 0x2489490);
        put(object.data(), 8, parent);
        std::memcpy(object.data() + 16, path.data(), path.size());
        put(object.data(), 272, offset);
    }
    Address address() const { return reinterpret_cast<Address>(object.data()); }
};
Mount mount(const char* prefix, std::vector<Address>& devices) {
    Mount result{};
    result.path = reinterpret_cast<Address>(prefix);
    result.length = static_cast<std::uint16_t>(std::strlen(prefix));
    result.colon = static_cast<std::int16_t>(std::strchr(prefix, ':') - prefix);
    result.devices = reinterpret_cast<Address>(devices.data());
    result.count = result.capacity = static_cast<std::uint16_t>(devices.size());
    return result;
}
void captured_game_mounts(const fs::path& snapshot_path, const fs::path& game) {
    std::ifstream stream(snapshot_path);
    auto snapshot = nlohmann::json::parse(stream);
    CHECK(snapshot.at("executable_sha256") == "69da07ff67d05e9ded11289e597e8b8dc5855b0a429c085f37d148dc267cb2c5");
    const auto& graph = snapshot.at("mounts");
    CHECK(graph.at("devices").size() <= 1024 && graph.at("groups").size() <= 4096);
    std::vector<std::uint8_t> memory(0x2c06a40);
    auto image = reinterpret_cast<Address>(memory.data());
    struct Record {
        std::array<std::uint8_t, 288> bytes{};
        std::string path;
    };
    std::map<Address, std::unique_ptr<Record>> devices;
    for (const auto& item : graph.at("devices"))
        devices.emplace(item.at("address").get<Address>(), std::make_unique<Record>());
    for (const auto& item : graph.at("devices")) {
        auto& record = *devices.at(item.at("address").get<Address>());
        auto pointer = record.bytes.data();
        record.path = item.at("path").get<std::string>();
        auto parent = item.at("parent").get<Address>();
        auto parent_address =
            devices.contains(parent) ? reinterpret_cast<Address>(devices.at(parent)->bytes.data()) : 0;
        put(pointer, 0, image + item.at("vtable_rva").get<Address>());
        if (item.at("kind") == "archive") {
            put(pointer, 88, parent_address);
            put(pointer, 96, item.at("offset").get<std::int32_t>());
            put(pointer, 136, reinterpret_cast<Address>(record.path.c_str()));
            put(pointer, 144, static_cast<std::uint16_t>(record.path.size()));
            put(pointer, 146, static_cast<std::uint16_t>(record.path.size() + 1));
        } else if (item.at("kind") == "relative") {
            CHECK(record.path.size() < 256 && parent_address);
            put(pointer, 8, parent_address);
            std::memcpy(pointer + 16, record.path.c_str(), record.path.size() + 1);
            put(pointer, 272, item.at("offset").get<std::int32_t>());
        } else
            CHECK(item.at("kind") == "local");
    }
    std::vector<std::string> prefixes;
    std::vector<std::vector<Address>> arrays;
    std::vector<Mount> groups;
    prefixes.reserve(graph.at("groups").size());
    arrays.reserve(prefixes.capacity());
    groups.reserve(prefixes.capacity());
    for (const auto& group : graph.at("groups")) {
        prefixes.push_back(group.at("prefix").get<std::string>());
        arrays.emplace_back();
        for (const auto& device : group.at("devices"))
            arrays.back().push_back(reinterpret_cast<Address>(devices.at(device.get<Address>())->bytes.data()));
        groups.push_back(mount(prefixes.back().c_str(), arrays.back()));
        CHECK(groups.back().colon == group.at("colon"));
    }
    put(memory.data(), 0x2c06a08, reinterpret_cast<Address>(groups.data()));
    put(memory.data(), 0x2c06a10, static_cast<std::uint16_t>(groups.size()));
    put(memory.data(), 0x286aa58, static_cast<std::uint8_t>(graph.at("longest_prefix").get<bool>()));
    auto source = discover(game / "SandLoader/mods");
    auto mod =
        std::find_if(source.packages.begin(), source.packages.end(), [](const auto& p) { return p.id == "VisualV"; });
    CHECK(mod != source.packages.end());
    std::vector<std::string> inputs;
    for (const auto& file : source.candidates)
        if (file.mod_id == mod->id) {
            std::string path;
            if (file.relative_path.starts_with("update/update.rpf/common/"))
                path = "common:/" + file.relative_path.substr(25);
            else if (file.relative_path.starts_with("update/update.rpf/x64/"))
                path = "platform:/" + file.relative_path.substr(22);
            else
                throw std::runtime_error("unexpected installed VisualV path: " + file.relative_path);
            if (path.ends_with("/clouds.xml") || path.ends_with("/visualsettings.dat"))
                path.replace(0, 7, "commoncrc:");
            inputs.push_back(std::move(path));
        }
    CHECK(inputs.size() == 41);
    auto output = fs::temp_directory_path() / ("sandloader-native-mounts-" + std::to_string(std::random_device{}()));
    auto crypto = Crypto::load(game / "SandLoader.keys");
    mod->enabled = true;
    auto on = resolve_package_state(source);
    auto on_build = build_patches(game, on, output / "on", true);
    CHECK(on_build.failed_archives.empty());
    mod->enabled = false;
    auto off = resolve_package_state(source);
    auto off_build = build_patches(game, off, output / "off", true);
    CHECK(off_build.failed_archives.empty());
    PackageReader before(game, on, on_build, crypto), after(game, off, off_build, crypto);
    NativePackageFiles files(before, after,
                             [&](std::span<const std::string> paths) { return capture_locked(image, game, paths); });
    files.capture(inputs);
    files.verify_mounts();
    for (const auto& file : source.candidates)
        if (file.mod_id == mod->id) CHECK(files.covers(file.relative_path));
    auto paths = capture_locked(image, game, inputs);
    nlohmann::json resolved = nlohmann::json::array();
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        auto old = files.read(inputs[i], false), next = files.read(inputs[i], true);
        auto old_winner = before.read_first(paths[i]), next_winner = after.read_first(paths[i]);
        CHECK(old_winner && next_winner && old_winner->bytes == old && next_winner->bytes == next);
        resolved.push_back({{"path", inputs[i]},
                            {"candidates", paths[i]},
                            {"on_source", old_winner->archive_path},
                            {"off_source", next_winner->archive_path},
                            {"on_bytes", old.size()},
                            {"off_bytes", next.size()},
                            {"on_sha256", native_ui::sha256(old)},
                            {"off_sha256", native_ui::sha256(next)}});
    }
    std::ofstream report(output / "resolved.json");
    report << resolved.dump(2) << '\n';
    CHECK(report.good());
    std::cout << "Captured native mounts resolved all " << inputs.size() << " VisualV files ON/OFF; report "
              << trace_path(output / "resolved.json") << '\n';
}
}  // namespace
int main(int argc, char** argv) {
    try {
        // The decoder only reads these fields; no captured game image is executed.
        std::vector<std::uint8_t> memory(0x2c06a40);
        auto image = reinterpret_cast<Address>(memory.data());
        auto root = fs::temp_directory_path() / ("sandloader-mounts-" + std::to_string(std::random_device{}()));
        fs::create_directories(root);
        Pack base(image, trace_path(root / "common.rpf"), 8), update(image, trace_path(root / "update/update.rpf"), 8);
        Relative common(image, update.address(), "update:/common", 7);
        Relative crc_base(image, base.address(), "common:/", 10),
            crc_update(image, update.address(), "update:/common", 10);
        // Init removes trailing slash from the relative root.
        crc_base.object[16 + 7] = 0;
        std::vector<Address> common_devices{base.address(), common.address()},
            crc_devices{crc_base.address(), crc_update.address()};
        std::vector<Mount> groups{mount("common:/", common_devices), mount("commoncrc:/", crc_devices)};
        auto bind = [&] {
            put(memory.data(), 0x2c06a08, reinterpret_cast<Address>(groups.data()));
            put(memory.data(), 0x2c06a10, static_cast<std::uint16_t>(groups.size()));
        };
        bind();
        std::vector<std::string> inputs{"common:/data/weather.xml", "COMMONCRC:\\data\\weather.xml"};
        auto paths = capture_locked(image, root, inputs);
        const std::vector<std::string> expected{"update/update.rpf/common/data/weather.xml",
                                                "common.rpf/data/weather.xml"};
        CHECK(paths.size() == 2 && paths[0] == expected && paths[1] == expected);
        // Desired generation lookup uses mount priority, including a lower-priority mod.
        write_test_crypto(root);
        auto common_bytes = fixture({{"weather.xml", {'S'}}, {"empty.bin", {}}});
        write_file(root / "common.rpf", common_bytes);
        Toc common_toc;
        {
            ArchiveFile file(root / "common.rpf");
            common_toc = read_toc(file, 0);
        }
        Entry data;
        data.kind = EntryKind::directory;
        data.name = static_cast<unsigned>(common_toc.names.size());
        data.first = 2;
        data.count = 2;
        common_toc.names.insert(common_toc.names.end(), {'d', 'a', 't', 'a', 0});
        common_toc.entries.insert(common_toc.entries.begin() + 1, data);
        common_toc.entries[0].count = 1;
        auto common_header = encode_toc(common_toc);
        CHECK(common_header.size() <= 512);
        std::copy(common_header.begin(), common_header.end(), common_bytes.begin());
        write_file(root / "common.rpf", common_bytes);
        write_file(root / "update/update.rpf", fixture({{"untouched.bin", {'K'}}}));
        Discovery source;
        ModPackage mod;
        mod.id = "Lower";
        source.packages.push_back(mod);
        auto lower = classify(root / "weather.xml", "common.rpf/data/weather.xml");
        lower.mod_id = "Lower";
        write_file(lower.disk_path, {'L'});
        source.candidates.push_back(lower);
        auto state = resolve_package_state(source);
        auto crypto = Crypto::load(root / "SandLoader.keys");
        auto built = build_patches(root, state, root / "generation", false);
        CHECK(built.failed_archives.empty() && built.diagnostics.empty());
        PackageReader reader(root, state, built, crypto);
        auto winner = reader.read_first(paths[0]);
        CHECK(winner && winner->bytes == Bytes{'L'} && winner->archive_path == "common.rpf/data/weather.xml");
        auto high_source = source;
        ModPackage upper;
        upper.id = "Upper";
        upper.priority = 200;
        high_source.packages.push_back(upper);
        auto higher = classify(root / "higher.xml", "update/update.rpf/common/data/weather.xml");
        higher.mod_id = "Upper";
        higher.priority = 200;
        write_file(higher.disk_path, {'H'});
        high_source.candidates.push_back(higher);
        auto high_state = resolve_package_state(high_source);
        auto high_build = build_patches(root, high_state, root / "high-generation", false);
        CHECK(high_build.failed_archives.empty());
        PackageReader high_reader(root, high_state, high_build, crypto);
        unsigned mount_reads = 0;
        NativePackageFiles captured(high_reader, reader, [&](std::span<const std::string> requests) {
            ++mount_reads;
            return capture_locked(image, root, requests);
        });
        captured.capture(inputs);
        CHECK(captured.read("COMMON:\\data\\weather.xml", false) == Bytes{'H'});
        CHECK(captured.read("common:/data/weather.xml", true) == Bytes{'L'} && mount_reads == 1);
        CHECK(captured.files(false).size() == 2 && captured.files(true).size() == 2);
        CHECK(captured.files(false)[0].bytes == Bytes{'H'} && captured.files(true)[0].bytes == Bytes{'L'});
        captured.verify_mounts();
        CHECK(captured.covers("common.rpf/data/weather.xml"));
        CHECK(captured.covers("update/update.rpf/common/data/weather.xml"));
        CHECK(!captured.covers("update/update.rpf"));
        CHECK(!captured.covers("common.rpf/data/handling.meta"));
        const std::array missing{std::string("common:/data/missing.xml")};
        captured.capture(missing);
        CHECK(captured.files(true).size() == 3 && !captured.files(true)[0].bytes);
        bool absent = false;
        try {
            captured.read(missing.front(), true);
        } catch (...) { absent = true; }
        CHECK(absent);
        CHECK(captured.read("common:/data/empty.bin", true).empty());
        CHECK(captured.files(true)[0].bytes && captured.files(true)[0].bytes->empty());
        write_file(root / "corrupt.rpf", {'B', 'A', 'D'});
        NativePackageFiles failure(high_reader, reader, [](std::span<const std::string> requests) {
            std::vector<std::vector<std::string>> result;
            for (const auto& path : requests)
                result.push_back(
                    path.ends_with("weather.xml")
                        ? std::vector<std::string>{"common.rpf/data/weather.xml"}
                        : std::vector<std::string>{"corrupt.rpf/data/weather.xml", "common.rpf/data/weather.xml"});
            return result;
        });
        bool corrupt = false;
        try {
            failure.capture(std::array{std::string("common:/data/weather.xml"), std::string("common:/broken.xml")});
        } catch (...) { corrupt = true; }
        CHECK(corrupt && failure.files(false).empty() && failure.files(true).empty());
        for (const auto& bad :
             std::vector<std::string>{"common:/../x.xml", "common:/data//x.xml", std::string("common:/a\0b", 11)}) {
            bool rejected = false;
            try {
                captured.read(bad, true);
            } catch (...) { rejected = true; }
            CHECK(rejected);
        }
        // Native remount order must be reflected on the next snapshot.
        std::reverse(common_devices.begin(), common_devices.end());
        CHECK(capture_locked(image, root, inputs)[0] == std::vector<std::string>({expected[1], expected[0]}));
        bool moved = false;
        try {
            captured.verify_mounts();
        } catch (...) { moved = true; }
        CHECK(moved);
        CHECK(captured.read("common:/data/weather.xml", true) == Bytes{'L'});
        std::reverse(common_devices.begin(), common_devices.end());
        captured.verify_mounts();
        put(common.object.data(), 0, image + 0x25ef2a0);
        CHECK(capture_locked(image, root, inputs)[0] == expected);
        put(common.object.data(), 0, image + 0x2489490);
        {
            Address local_vtable = image + 0x24892c0;
            Relative loose(image, reinterpret_cast<Address>(&local_vtable), "common", 7);
            auto with_loose = common_devices;
            with_loose.push_back(loose.address());
            groups[0] = mount("common:/", with_loose);
            bind();
            auto loose_paths = capture_locked(image, root, inputs)[0];
            CHECK(loose_paths.front() == "common/data/weather.xml");
            CHECK(reader.read_first(loose_paths)->bytes == Bytes{'L'});  // Missing loose file falls through.
            write_file(root / "common/data/weather.xml", {'C'});
            CHECK(reader.read_first(loose_paths)->bytes == Bytes{'C'});
            CHECK(high_reader.read_first(loose_paths)->bytes == Bytes{'C'});
            bool oversized = false;
            try {
                reader.read_first(loose_paths, 0);
            } catch (...) { oversized = true; }
            CHECK(oversized);
            bool directory = false;
            try {
                reader.read_first(std::array{std::string("common/data")});
            } catch (...) { directory = true; }
            CHECK(directory);
            groups[0] = mount("common:/", common_devices);
            bind();
        }
        // Relative wrapper -> nested pack -> parent pack preserves the whole chain.
        Pack platform(image, "x64b.rpf", 10);
        Pack child(image, "platform:/levels/gta5/cloudhats/v_clouds.rpf", 8, platform.address());
        Relative clouds(image, child.address(), "clouds:", 9);
        std::vector<Address> platform_devices{clouds.address()};
        groups.push_back(mount("platform:/", platform_devices));
        bind();
        std::vector<std::string> cloud_input{"platform:/shape.bin"};
        CHECK(capture_locked(image, root, cloud_input)[0] ==
              std::vector<std::string>{"x64b.rpf/levels/gta5/cloudhats/v_clouds.rpf/shape.bin"});
        // Exact prefix selection follows the native longest-prefix switch.
        Pack special(image, "special.rpf", 13);
        std::vector<Address> special_devices{special.address()};
        groups.push_back(mount("common:/data/", special_devices));
        bind();
        paths = capture_locked(image, root, inputs);
        CHECK(paths[0].size() == 3 && paths[0][0] == "special.rpf/weather.xml");
        put(memory.data(), 0x286aa58, std::uint8_t{1});
        CHECK(capture_locked(image, root, inputs)[0] == std::vector<std::string>{"special.rpf/weather.xml"});
        CHECK(capture_locked(image, root, inputs)[1] == expected);
        auto rejects = [&](const std::vector<std::string>& requests) {
            bool rejected = false;
            try {
                capture_locked(image, root, requests);
            } catch (...) { rejected = true; }
            CHECK(rejected);
        };
        for (const auto& bad : std::vector<std::string>{"dlc_test:/data/weather.xml", "common:data/weather.xml",
                                                        "common:/../weather.xml", std::string("common:/x\0.xml", 14)})
            rejects({bad});
        put(special.object.data(), 96, std::int32_t{-1});
        rejects(inputs);
        put(special.object.data(), 96, std::int32_t{13});
        put(special.object.data(), 0, Address{0x1234});
        rejects(inputs);
        put(special.object.data(), 0, image + 0x2488e90);
        put(special.object.data(), 146, std::uint16_t{1});
        rejects(inputs);
        put(special.object.data(), 146, static_cast<std::uint16_t>(special.name.size() + 1));
        auto previous = groups[0].devices;
        groups[0].devices = 1;
        put(memory.data(), 0x286aa58, std::uint8_t{0});
        rejects(inputs);
        groups[0].devices = previous;
        // A wrapper cycle fails instead of recursively walking forever.
        put(clouds.object.data(), 8, clouds.address());
        rejects(cloud_input);
        Pack outside(image, "C:/outside/game.rpf", 13);
        special_devices[0] = outside.address();
        rejects(inputs);
        if (argc > 2) captured_game_mounts(argv[1], argv[2]);
        std::cout << "Native archive mount order and fallback tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
