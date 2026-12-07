#include "game/live_files.cpp"
#include "fixtures.hpp"
#include "sandloader/crypto.hpp"
#include <iostream>
#include <random>
#include <thread>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace {
int underlying = 0, original_calls = 0;
int cached_header = 0;
void* resolve(const char*, bool) {
    ++original_calls;
    return &underlying;
}
void* cache_lookup(void*, const char*) { return &cached_header; }
}  // namespace
int main(int argc, char** argv) {
    try {
        using namespace sandloader;
        using namespace sandloader::live_files;
        auto root = fs::temp_directory_path() / ("sandloader-routes-" + std::to_string(std::random_device{}()));
        auto crypto =
            Crypto::load(argc > 2 ? fs::path(argv[2]) : fs::current_path() / "crypto-fixtures/SandLoader.keys");
        Registry registry(reinterpret_cast<void*>(0x12340000), root, resolve, crypto, {});
        active_registry = &registry;
        original_cache_lookup = cache_lookup;
        auto make = [&](std::uint8_t value) {
            return stage(std::vector<File>{{"common:/data/weather.xml", Bytes{value}},
                                           {"commoncrc:/data/weather.xml", Bytes{value}},
                                           {"common:/data/removed.xml", std::nullopt}});
        };
        auto on = make('A');
        CHECK(current() == nullptr);
        CHECK(get_device_hook("common:/data/weather.xml", true) == &underlying);
        CHECK(!publish(on));
        auto first = static_cast<RelativeDevice*>(get_device_hook("COMMON:\\data\\weather.xml", true));
        CHECK(first && first->underlying == &underlying && first->vtable == reinterpret_cast<void*>(0x12340000));
        CHECK(first->offset == std::string_view("common:/data/weather.xml").size());
        CHECK(read_loose(fs::u8path(first->path.data())) == Bytes{'A'});
        CHECK(cache_lookup_hook(first, "common:/data/weather.xml") == nullptr);
        CHECK(cache_lookup_hook(&underlying, "platform:/stock.rpf") == &cached_header);
        auto alias = static_cast<RelativeDevice*>(get_device_hook("commoncrc:/data/weather.xml", true));
        CHECK(alias != first && std::string(alias->path.data()) == first->path.data());
        CHECK(get_device_hook("common:/data/removed.xml", true) == nullptr);
        CHECK(get_device_hook("common:/data/removed.xml", false) == &underlying);
        CHECK(get_device_hook("common:/data/untouched.xml", true) == &underlying);
        auto off = make('B');
        CHECK(read_loose(snapshot_path(off, "common:/data/weather.xml")) == Bytes{'B'});
        CHECK(snapshot_path(on, "commoncrc:/data/weather.xml") == fs::u8path(first->path.data()));
        bool no_snapshot = false;
        try {
            snapshot_path(off, "common:/data/removed.xml");
        } catch (...) { no_snapshot = true; }
        CHECK(no_snapshot);
        CHECK(get_device_hook("common:/data/weather.xml", true) == first);  // Staging cannot publish early.
        auto old = publish(off);
        CHECK(old == on);
        auto second = static_cast<RelativeDevice*>(get_device_hook("common:/data/weather.xml", true));
        CHECK(second != first && read_loose(fs::u8path(second->path.data())) == Bytes{'B'});
        CHECK(cache_lookup_hook(first, "platform:/old.rpf") == nullptr);
        CHECK(cache_lookup_hook(second, "platform:/new.rpf") == nullptr);
        on.reset();
        old.reset();
        CHECK(read_loose(fs::u8path(first->path.data())) ==
              Bytes{'A'});  // Borrowed native devices outlive generations.
        auto restored = make('A');
        publish(restored);
        CHECK(get_device_hook("common:/data/weather.xml", true) == first);  // Content/device reuse across toggles.
        std::atomic<bool> stop = false, bad_read = false;
        std::atomic<unsigned> reads_done = 0;
        std::thread reads([&] {
            while (!stop.load()) {
                auto pointer = get_device_hook("common:/data/weather.xml", true);
                if (pointer != first && pointer != second) bad_read = true;
                if (get_device_hook("common:/data/removed.xml", true) != nullptr) bad_read = true;
                ++reads_done;
            }
        });
        while (!reads_done.load()) std::this_thread::yield();
        for (unsigned i = 0; i < 1000; ++i) {
            publish(off);
            publish(restored);
            std::this_thread::yield();
        }
        stop = true;
        reads.join();
        CHECK(!bad_read && reads_done > 0);
        std::size_t blobs = 0;
        for (const auto& entry : fs::directory_iterator(root))
            if (entry.is_regular_file()) ++blobs;
        CHECK(blobs == 2);
        auto plain = fixture({{"cloud.ytyp", Bytes(40, 'C')}});
        auto archive_routes = stage(std::vector<File>{{"platform:/clouds/v_clouds.rpf", plain}});
        ArchiveFile archive_file(snapshot_path(archive_routes, "platform:/clouds/v_clouds.rpf"));
        auto archive_header = archive_file.read(0, 16);
        std::uint32_t mode = 0;
        std::memcpy(&mode, archive_header.data() + 12, 4);
        CHECK(mode == rpf_ng);  // Retail always decrypts entries and rejects OPEN for names.
        auto toc = read_toc(archive_file, 0, &crypto);
        CHECK(toc.find("cloud.ytyp") == 1);
        // Async header placement uses the registered archive name, not the mapped cache path.
        auto streamed_toc = read_toc(archive_file, 0, &crypto, "v_clouds.rpf", archive_file.size());
        CHECK(streamed_toc.entries == toc.entries && streamed_toc.names == toc.names);
        auto other_routes = stage(std::vector<File>{{"platform:/clouds/other.rpf", plain}});
        auto other_path = snapshot_path(other_routes, "platform:/clouds/other.rpf");
        CHECK(other_path != snapshot_path(archive_routes, "platform:/clouds/v_clouds.rpf"));
        ArchiveFile other_archive(other_path);
        auto other_toc = read_toc(other_archive, 0, &crypto, "other.rpf", other_archive.size());
        CHECK(other_toc.entries == toc.entries && other_toc.names == toc.names);
        CHECK(read_binary(archive_file, toc, 1, 0, &crypto) == Bytes(40, 'C'));
        CHECK(archive_file.size() == plain.size());
        CHECK(archive_file.read(512, plain.size() - 512) == Bytes(plain.begin() + 512, plain.end()));
        CHECK(snapshot_path(stage(std::vector<File>{{"platform:/clouds/v_clouds.rpf", plain}}),
                            "platform:/clouds/v_clouds.rpf") ==
              snapshot_path(archive_routes, "platform:/clouds/v_clouds.rpf"));
        for (unsigned field : {0u, 4u, 8u, 12u}) {
            auto malformed = plain;
            std::fill_n(malformed.begin() + field, 4, 0xff);
            bool refused = false;
            try {
                stage(std::vector<File>{{"platform:/bad.rpf", malformed}});
            } catch (...) { refused = true; }
            CHECK(refused && current() == restored);
        }
        if (argc > 1) {
            ArchiveFile original(argv[1]);
            auto original_toc = read_toc(original, 0);
            auto input = read_loose(argv[1]);
            auto routes = stage(std::vector<File>{{"platform:/clouds/v_clouds.rpf", input}});
            ArchiveFile encoded(snapshot_path(routes, "platform:/clouds/v_clouds.rpf"));
            auto decoded = read_toc(encoded, 0, &crypto);
            auto streamed = read_toc(encoded, 0, &crypto, "v_clouds.rpf", encoded.size());
            CHECK(streamed.entries == decoded.entries && streamed.names == decoded.names);
            CHECK(decoded.encryption == rpf_ng && decoded.entries == original_toc.entries &&
                  decoded.names == original_toc.names);
            auto header_size = 16 + decoded.entries.size() * 16 + decoded.names.size();
            CHECK(encoded.size() == input.size());
            CHECK(encoded.read(header_size, input.size() - header_size) ==
                  Bytes(input.begin() + header_size, input.end()));
            std::cout << "Real archive: " << decoded.entries.size()
                      << " entries and names round-trip; all payload bytes unchanged\n";
        }
        bool rejected = false;
        try {
            stage(std::vector<File>{{"common:/../bad.xml", Bytes{'X'}}});
        } catch (...) { rejected = true; }
        CHECK(rejected && current() == restored);
        rejected = false;
        try {
            stage(std::vector<File>{{"common:/a.xml", Bytes{'X'}}, {"COMMON:\\a.xml", Bytes{'Y'}}});
        } catch (...) { rejected = true; }
        CHECK(rejected && current() == restored);
        // An existing damaged blob must not silently become the new live file.
        write_file(fs::u8path(first->path.data()), {'X'});
        rejected = false;
        try {
            make('A');
        } catch (...) { rejected = true; }
        CHECK(rejected && current() == restored);
        CHECK(publish(nullptr) == restored);
        CHECK(read_loose(snapshot_path(off, "common:/data/weather.xml")) == Bytes{'B'});
        CHECK(get_device_hook("common:/data/weather.xml", true) == &underlying);
        active_registry = nullptr;
        std::cout << "Immutable native file routes, absence masking and publication rollback tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
