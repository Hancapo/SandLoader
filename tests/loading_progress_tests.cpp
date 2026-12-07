#include "runtime/loading_progress.hpp"
#include "runtime/loading_ui.hpp"
#include "fixtures.hpp"
#include <iostream>
#include <random>
#include <thread>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)

int main() {
    try {
        sandloader::LoadingProgress display;
        display.update("Patching 1/2: common/data/test.xml");
        CHECK(!display.next(7, true));

        // Enhanced's feed/artwork renderer uses an earlier initialization label.
        for (auto label : {"LOADING_SOCIAL_CLUB", "LOADING_MAINMENU_L"}) {
            sandloader::LoadingProgress startup;
            startup.observe(0, label, true, 6);
            startup.update("Patching 1/2: startup.xml");
            auto shown = startup.next(6, true);
            CHECK(shown && !shown->localized && shown->text.find("startup.xml") != std::string::npos);
            startup.finish();
            auto restored = startup.next(6, true);
            CHECK(restored && restored->localized && restored->text == label);
        }
        display.observe(0, "LOADING_SPLAYER_L", true, 7);
        auto text = display.next(7, true);
        CHECK(text && !text->localized && text->text == "SandLoader: Patching 1/2: common/data/test.xml");
        CHECK(!display.next(7, true));
        display.observe(1, "UNRELATED_SLOT", true, 7);
        display.update("Patching 2/2: next.xml");
        CHECK(display.next(7, true)->text == "SandLoader: Patching 2/2: next.xml");
        display.finish();
        text = display.next(7, true);
        CHECK(text && text->localized && text->text == "LOADING_SPLAYER_L");
        CHECK(!display.next(7, true));

        for (unsigned change = 0; change < 4; ++change) {
            sandloader::LoadingProgress interrupted;
            interrupted.observe(0, "LOADING_SPLAYER_L", true, 7);
            CHECK(interrupted.next(7, true));
            if (change == 0)
                interrupted.observe(0, "HUD_JOINING", true, 7);
            else if (change == 1)
                CHECK(!interrupted.next(8, true));
            else if (change == 2)
                interrupted.observe(1, "LOADING_MPLAYER_L", true, 7);
            else
                interrupted.observe(0, nullptr, false, 7);
            interrupted.finish();
            CHECK(!interrupted.next(7, true));
        }
        sandloader::LoadingProgress suspended;
        suspended.observe(0, "LOADING_SPLAYER_L", true, 7);
        CHECK(suspended.next(7, true));
        CHECK(!suspended.next(7, false));
        suspended.finish();
        CHECK(!suspended.next(7, false));
        auto restored = suspended.next(7, true);
        CHECK(restored && restored->localized);
        sandloader::LoadingProgress finished;
        finished.finish();
        finished.observe(0, "LOADING_SPLAYER_L", true, 7);
        CHECK(!finished.next(7, true));

        // Reproduce the live order: construction completes before the UI appears.
        sandloader::LoadingProgress reading;
        reading.finish();
        reading.patch_read("update/update.rpf/common/data/gta5.meta");
        reading.observe(0, "LOADING_SPLAYER_L", true, 7);
        auto early = reading.next(7, true, 27800);  // Preserve reads before the UI appears.
        CHECK(early && early->text == "SandLoader: Patching gta5.meta");
        reading.patch_read("update/update.rpf/common/data/gta5.meta");
        auto live = reading.next(7, true, 27802);
        CHECK(!live);  // Repeated chunks of the same file do not create new entries.
        CHECK(!reading.next(7, true, 27803));
        reading.observe(0, "LOADING_SPLAYER_L", true, 7);  // GTA rewrites its text each frame.
        CHECK(reading.next(7, true, 27804)->text == early->text);
        reading.patch_read("update/update.rpf/common/data/gameconfig.xml");
        CHECK(reading.next(7, true, 28101)->text == "SandLoader: Patching gameconfig.xml");
        CHECK(!reading.next(7, false, 30000));  // Restore only when the movie can render.
        CHECK(!reading.next(7, true, 30001));   // No synthetic stock-label restoration.
        CHECK(!reading.next(7, true, 30002));
        reading.patch_read("update/update.rpf/common/data/gta5.meta");
        CHECK(!reading.next(7, true, 31001));  // File already displayed in this context.
        reading.observe(1, "LOADING_MPLAYER_L", true, 7);
        reading.patch_read("update/update.rpf/common/data/gta5.meta");
        CHECK(!reading.next(7, true, 31101));
        reading.observe(0, "LOADING_SPLAYER_L", true, 7);
        CHECK(!reading.next(7, true, 31102));  // Discard reads during another loading mode.
        CHECK(!reading.next(8, true, 31103));
        reading.patch_read("update/update.rpf/common/data/gta5.meta");
        CHECK(!reading.next(8, true, 31401));  // Reads cannot claim a different screen.

        sandloader::LoadingProgress burst;
        burst.finish();
        burst.observe(0, "LOADING_SOCIAL_CLUB", true, 7);
        burst.patch_read("update/update.rpf/common/data/gta5.meta");
        CHECK(burst.next(7, true, 101));
        burst.patch_read("update/update.rpf/common/data/gameconfig.xml");
        burst.patch_read("update/update.rpf/common/data/visualsettings.dat");
        CHECK(!burst.next(7, true, 200));
        CHECK(burst.next(7, true, 351)->text == "SandLoader: Patching gameconfig.xml");
        burst.observe(0, "LOADING_SPLAYER_L", true, 7);
        CHECK(burst.next(7, true, 352)->text == "SandLoader: Patching gameconfig.xml");
        CHECK(burst.next(7, true, 601)->text == "SandLoader: Patching visualsettings.dat");
        CHECK(!burst.next(7, true, 851));
        burst.observe(0, "LOADING_SPLAYER_L", true, 7);
        CHECK(!burst.next(7, true, 852));  // GTA owns the label once the chain drains.

        sandloader::LoadingProgress transitioned;
        transitioned.finish();
        transitioned.patch_read("outer.rpf/early.meta");
        CHECK(!transitioned.next(0xffff, true, 100));  // Intro rendering does not lose early reads.
        transitioned.observe(0, "LOADING_SPLAYER_L", true, 7);
        CHECK(transitioned.next(7, true, 101)->text == "SandLoader: Patching early.meta");
        transitioned.patch_read("outer.rpf/discard.meta");
        CHECK(!transitioned.next(8, true, 102));
        transitioned.observe(0, "LOADING_SPLAYER_L", true, 8);
        CHECK(!transitioned.next(8, true, 103));
        transitioned.patch_read("outer.rpf/new.meta");
        CHECK(transitioned.next(8, true, 104)->text == "SandLoader: Patching new.meta");

        sandloader::LoadingProgress concurrent;
        concurrent.finish();
        concurrent.observe(0, "LOADING_SPLAYER_L", true, 7);
        std::thread read_writer([&] {
            for (unsigned i = 0; i < 100; ++i)
                for (unsigned chunk = 0; chunk < 3; ++chunk)
                    concurrent.patch_read("outer.rpf/" + std::to_string(i) + ".meta");
        });
        unsigned shown_files = 0;
        std::uint64_t frame_time = 0;
        auto consume = [&] {
            if (auto item = concurrent.next(7, true, frame_time += 250)) {
                CHECK(item->file_changed &&
                      item->text == "SandLoader: Patching " + std::to_string(shown_files) + ".meta");
                ++shown_files;
            }
        };
        for (unsigned i = 0; i < 100; ++i) consume();
        read_writer.join();
        for (unsigned i = 0; i < 101; ++i) consume();
        CHECK(shown_files == 100);

        sandloader::LoadingProgress escaped;
        escaped.update("<bad>~r~\n" + std::string(400, 'x'));
        escaped.observe(0, "LOADING_SPLAYER_L", true, 1);
        text = escaped.next(1, true);
        CHECK(text && text->text.size() <= 220);
        CHECK(text->text.find_first_of("<>~\n") == std::string::npos);
        std::thread writer([&] {
            for (unsigned i = 0; i < 1000; ++i) escaped.update(std::to_string(i));
        });
        for (unsigned i = 0; i < 1000; ++i) (void)escaped.next(1, true);
        writer.join();
        escaped.finish();
        CHECK(escaped.next(1, true)->localized);

        auto root = sandloader::fs::current_path() / "progress-fixtures";
        auto unsupported = root / "unsupported";
        write_file(unsupported / "GTA5_Enhanced.exe", sandloader::Bytes(64, 0x42));
        std::string guard_log;
        CHECK(!sandloader::loading_ui::start(unsupported / "GTA5_Enhanced.exe", false,
                                             sandloader::Trace([&](std::string_view text) { guard_log += text; })));
        CHECK(guard_log.find("disabled by [Experimental] LoadingScreenProgress") != std::string::npos);
        CHECK(!sandloader::loading_ui::start(unsupported / "GTA5_Enhanced.exe", true,
                                             sandloader::Trace([&](std::string_view text) { guard_log += text; })));
        CHECK(guard_log.find("unsupported executable identity") != std::string::npos);
        write_test_crypto(root);
        write_file(root / "outer.rpf",
                   fixture({{"one.bin", sandloader::Bytes(8, 'O')}, {"two.bin", sandloader::Bytes(8, 'O')}}));
        sandloader::Discovery mods;
        for (auto name : {"one.bin", "two.bin"}) {
            auto mod = sandloader::classify({}, std::string("outer.rpf/") + name);
            mod.generated = sandloader::Bytes(8, 'N');
            sandloader::add_override(mods, std::move(mod));
        }
        std::vector<std::string> events;
        auto built = sandloader::build_patches(
            root, mods, root, false, {}, sandloader::Trace([&](std::string_view text) { events.emplace_back(text); }));
        CHECK(built.diagnostics.empty() && built.patches.size() == 1);
        CHECK(std::find(events.begin(), events.end(), "Patching 1/2: outer.rpf/one.bin") != events.end());
        CHECK(std::find(events.begin(), events.end(), "Patching 2/2: outer.rpf/two.bin") != events.end());
        CHECK(events.front() == "Discovering crypto material" && events.back() == "Publishing patches");
        auto throwing = sandloader::build_patches(root, mods, root, false, {}, sandloader::Trace([](std::string_view) {
                                                      throw std::runtime_error("UI unavailable");
                                                  }));
        CHECK(throwing.diagnostics.empty() && throwing.patches.size() == 1);

        std::vector<std::string> applied;
        sandloader::Trace on_patch([&](std::string_view source) { applied.emplace_back(source); });
        sandloader::ArchivePatch named{"outer.rpf",
                                       {{4, {'A', 'B', 'C'}, false, "outer.rpf/gta5.meta"},
                                        {5, {'Z'}, false, "outer.rpf/nested.rpf/gameconfig.xml"}}};
        sandloader::Bytes read(2);
        CHECK(sandloader::overlay_read(named, 4, read, 2, on_patch) == 2);
        CHECK(read == sandloader::Bytes({'A', 'Z'}));
        CHECK(applied == std::vector<std::string>({"outer.rpf/gta5.meta", "outer.rpf/nested.rpf/gameconfig.xml"}));
        applied.clear();
        CHECK(sandloader::overlay_read(named, 0, read, 2, on_patch) == 2 && applied.empty());
        named.spans = {{100,
                        {'A', 'B', 'C', 'D'},
                        false,
                        "",
                        {{0, 2, "outer.rpf/child.rpf/first.bin"}, {2, 2, "outer.rpf/child.rpf/second.bin"}}}};
        CHECK(sandloader::overlay_read(named, 102, read, 0, on_patch) == 2);
        CHECK(applied == std::vector<std::string>({"outer.rpf/child.rpf/second.bin"}));
        named.spans = {{4, {'A', 'B', 'C'}, false, "outer.rpf/gta5.meta"},
                       {5, {'Z'}, false, "outer.rpf/nested.rpf/gameconfig.xml"}};
        applied.clear();
        named.spans[1].require_full_read = true;
        CHECK(sandloader::overlay_read(named, 4, read, 2, on_patch) == 2 &&
              applied == std::vector<std::string>({"outer.rpf/gta5.meta"}));
        named.spans = {{0, {'T', 'O', 'C'}}};
        applied.clear();
        CHECK(sandloader::overlay_read(named, 0, read, 2, on_patch) == 2 && applied.empty());
        unsigned named_payloads = 0;
        for (const auto& span : built.patches[0].spans)
            if (!span.source_path.empty()) {
                ++named_payloads;
                CHECK(span.source_path == "outer.rpf/one.bin" || span.source_path == "outer.rpf/two.bin");
                read.resize(1);
                applied.clear();
                CHECK(sandloader::overlay_read(built.patches[0], span.offset, read, 0, on_patch) == 1 &&
                      applied == std::vector<std::string>({span.source_path}));
            }
        CHECK(named_payloads == 2);

        write_file(root / "rpf.cache", {});
        auto outer = fixture({{"nested.rpf", fixture({{"gta5.meta", sandloader::Bytes(8, 'O')}})}});
        write_file(root / "nested-test.rpf", outer);
        for (auto size : {8u, 2048u}) {
            sandloader::Discovery nested_mods;
            auto mod = sandloader::classify({}, "nested-test.rpf/nested.rpf/gta5.meta");
            sandloader::Bytes payload(size);
            std::mt19937 random(17);
            for (auto& byte : payload) byte = static_cast<std::uint8_t>(random());
            mod.generated = payload;
            sandloader::add_override(nested_mods, std::move(mod));
            auto nested = sandloader::build_patches(root, nested_mods, root, true);
            CHECK(nested.patches.size() == 1);
            named_payloads = 0;
            for (const auto& span : nested.patches[0].spans)
                if (!span.source_path.empty()) {
                    ++named_payloads;
                    CHECK(span.source_path == "nested-test.rpf/nested.rpf/gta5.meta");
                    CHECK((span.offset >= outer.size()) == (size == 2048));
                    applied.clear();
                    CHECK(sandloader::overlay_read(nested.patches[0], span.offset, read, 0, on_patch) == 1 &&
                          applied == std::vector<std::string>({span.source_path}));
                    CHECK(sandloader::inflate_raw(span.bytes, payload.size()) == payload);
                }
            CHECK(named_payloads == 1);
        }
        std::cout << "Loading progress ownership, restoration, concurrency and builder events passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
