#include <windows.h>
#include "fixtures.hpp"
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
int wmain(int argc, wchar_t** argv) {
    try {
        CHECK(argc == 3);
        const std::wstring_view mode = argv[2];
        CHECK(mode == L"unwatched" || mode == L"watched" || mode == L"explicit" || mode == L"whole" ||
              mode == L"crypto-missing" || mode == L"stranded");
        // stranded: the packs sit in the old <game>/mods only, which is no longer read (one WARN SL199).
        const bool stranded = mode == L"stranded";
        wchar_t executable[32768]{};
        CHECK(GetModuleFileNameW(nullptr, executable, 32768));
        auto root = sandloader::fs::path(executable).parent_path();
        if (mode == L"crypto-missing")
            sandloader::fs::remove(root / "SandLoader.keys/aes.bin");
        else
            write_test_crypto(root);
        const std::string stock_dlc = "<Paths>\n</Paths>", user_dlc = "<Paths><Item>dlcpacks:/user/</Item></Paths>";
        const std::string config = "<PoolName>FragmentStore</PoolName><PoolSize value=\"1\"/>";
        auto disk = update_fixture(stock_dlc, config), loose = update_fixture(user_dlc, config);
        write_file(root / "update/update.rpf", disk);
        sandloader::fs::remove_all(root / "mods");
        if (stranded) sandloader::fs::remove_all(root / "SandLoader/mods");
        for (auto name : {"dlc.rpf", "dlc1.rpf", "dlc2.rpf"})
            write_file(root / (stranded ? "mods" : "SandLoader/mods") / "update/x64/dlcpacks/car" / name, fixture({}));
        auto watched = root / "SandLoader/mods/update/update.rpf/common/data/watch.bin";
        auto explicit_xml = root / "SandLoader/mods/update/update.rpf/common/data/dlclist.xml";
        auto whole = root / "SandLoader/mods/update--update.rpf";
        // These fixed fixture files are reset between serialized process runs.
        for (const auto& path : {watched, explicit_xml, whole}) sandloader::fs::remove(path);
        if (mode == L"watched" || mode == L"whole" || mode == L"crypto-missing") write_file(watched, {'N'});
        if (mode == L"explicit") write_file(explicit_xml, sandloader::Bytes(user_dlc.begin(), user_dlc.end()));
        if (mode == L"whole") write_file(whole, loose);
        // The log is written beside the ASI; a fixture-local copy keeps it beside this executable.
        sandloader::fs::copy_file(argv[1], root / "SandLoader.asi", sandloader::fs::copy_options::overwrite_existing);
        write_file(root / "SandLoader.log", {});
        CHECK(LoadLibraryW((root / "SandLoader.asi").c_str()));
        bool ready = false;
        for (unsigned attempt = 0; attempt < 400; ++attempt) {
            auto bytes = sandloader::read_loose(root / "SandLoader.log");
            auto log = std::string(bytes.begin(), bytes.end());
            if (log.find(mode == L"crypto-missing" || stranded
                             ? "ready: 0 archive patch records"
                             : "ready: 1 archive patch records") != std::string::npos) {
                if (mode == L"crypto-missing") CHECK(log.find("crypto material unavailable") != std::string::npos);
                auto warning = "SL199 MODS mods found in the old location " + sandloader::trace_path(root / "mods") +
                               "; move them to SandLoader\\mods";
                CHECK((log.find(warning) != std::string::npos) == stranded &&
                      (log.find("SL199") == log.rfind("SL199")));
                ready = true;
                break;
            }
            Sleep(10);
        }
        CHECK(ready);
        auto file = CreateFileW((root / "update/update.rpf").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, 0, nullptr);
        CHECK(file != INVALID_HANDLE_VALUE);
        LARGE_INTEGER size{};
        CHECK(GetFileSizeEx(file, &size) && size.QuadPart == static_cast<LONGLONG>(disk.size()));
        sandloader::Bytes visible(static_cast<std::size_t>(size.QuadPart));
        DWORD count = 0;
        CHECK(ReadFile(file, visible.data(), static_cast<DWORD>(visible.size()), &count, nullptr) &&
              count == visible.size());
        CHECK(CloseHandle(file));
        if (mode == L"unwatched" || mode == L"crypto-missing" || stranded) CHECK(visible == disk);
        if (stranded) {
            for (auto name : {"dlc.rpf", "dlc1.rpf", "dlc2.rpf"})
                CHECK(GetFileAttributesW((root / "update/x64/dlcpacks/car" / name).c_str()) == INVALID_FILE_ATTRIBUTES);
            CHECK(
                sandloader::fs::exists(root / "mods/update/x64/dlcpacks/car/dlc.rpf"));  // Nothing is moved or deleted.
            sandloader::fs::remove_all(root / "mods");
            std::cout << "old mods folder ignored with one SL199 warning\n";
            return 0;
        }
        if (mode == L"whole") CHECK(visible == loose);
        write_file(root / "observed.rpf", visible);
        sandloader::ArchiveFile observed(root / "observed.rpf");
        auto toc = sandloader::read_toc(observed, 0);
        auto read_text = [&](std::string_view path) {
            auto index = toc.find(path);
            CHECK(index);
            auto bytes = sandloader::read_binary(observed, toc, *index);
            return std::string(bytes.begin(), bytes.end());
        };
        auto expected_dlc = mode == L"watched" ? "<Paths>\n\t\t<Item>dlcpacks:/car/</Item>\r\n</Paths>"
                            : mode == L"explicit" || mode == L"whole" ? user_dlc
                                                                      : stock_dlc;
        CHECK(read_text("common/data/dlclist.xml") == expected_dlc);
        CHECK(read_text("common/data/gameconfig.xml") ==
              (mode == L"watched" || mode == L"explicit"
                   ? "<PoolName>FragmentStore</PoolName><PoolSize value=\"65000\"/>"
                   : config));
        CHECK(read_text("common/data/watch.bin") == (mode == L"watched" ? "N" : "O"));
        CHECK(sandloader::read_loose(root / "SandLoader/mods/update/x64/dlcpacks/car/dlc.rpf") == fixture({}));
        for (auto name : {"dlc.rpf", "dlc1.rpf", "dlc2.rpf"}) {
            auto dlc_file = CreateFileW((root / "update/x64/dlcpacks/car" / name).c_str(), GENERIC_READ,
                                        FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            CHECK(dlc_file != INVALID_HANDLE_VALUE);
            auto empty_archive = fixture({});
            sandloader::Bytes dlc_visible(empty_archive.size());
            CHECK(ReadFile(dlc_file, dlc_visible.data(), static_cast<DWORD>(dlc_visible.size()), &count, nullptr) &&
                  count == dlc_visible.size());
            CHECK(CloseHandle(dlc_file) && dlc_visible == empty_archive);
        }
        // A suffix that is not watched reads the physical stock file through a separate hard link.
        auto physical = root / "physical-update.bin";
        sandloader::fs::remove(physical);
        sandloader::fs::create_hard_link(root / "update/update.rpf", physical);
        CHECK(sandloader::read_loose(physical) == disk);
        sandloader::fs::remove(physical);
        std::cout << "automatic XML runtime scenario passed: " << sandloader::fs::path(mode).string() << '\n';
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
