#include <windows.h>
#include "fixtures.hpp"
#include "sandloader/crypto.hpp"
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(std::string("line ") + std::to_string(__LINE__) + ": " + #x);               \
    } while (false)
namespace fs = sandloader::fs;
using sandloader::Bytes;
// The fixture executable plays an Enhanced game (a GTA5_Enhanced.exe file beside it): SandLoader.asi rebuilds a mod's
// OPEN dlc.rpf with NG tables and serves it for the game path, and withholds one it cannot rebuild.
Bytes hooked_read(const fs::path& path) {
    auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(file != INVALID_HANDLE_VALUE);
    LARGE_INTEGER size{};
    CHECK(GetFileSizeEx(file, &size));
    Bytes bytes(static_cast<std::size_t>(size.QuadPart));
    DWORD count = 0;
    CHECK(ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) && count == bytes.size());
    CHECK(CloseHandle(file));
    return bytes;
}
Bytes text(std::string_view value) { return Bytes(value.begin(), value.end()); }
int wmain(int argc, wchar_t** argv) {
    try {
        CHECK(argc == 2);
        wchar_t executable[32768]{};
        CHECK(GetModuleFileNameW(nullptr, executable, 32768));
        auto root = fs::path(executable).parent_path();
        for (auto name : {"SandLoader", "SandLoader.keys", "update"}) fs::remove_all(root / name);
        write_file(root / "SandLoader.ini", text("[Log]\nLevel=debug\n"));
        write_file(root / "GTA5_Enhanced.exe", text("fixture marker; never executed"));
        fs::create_directories(root / "SandLoader.keys");
        for (auto name : {"aes.bin", "ng-decrypt.bin", "ng-encrypt.bin"})
            fs::copy_file(fs::current_path() / "crypto-fixtures/SandLoader.keys" / name,
                          root / "SandLoader.keys" / name);
        write_file(root / "update/update.rpf",
                   update_fixture("<Paths>\n</Paths>", "<PoolName>FragmentStore</PoolName><PoolSize value=\"1\"/>"));
        // An OpenIV-style OPEN pack with an OPEN nested archive, and one whose nested archive is damaged.
        auto nested = tree_fixture({{"file.bin", Bytes(900, 'F')}});
        auto good = tree_fixture({{"setup2.xml", text("<SSetupData/>")}, {"x64/a.rpf", nested}});
        Bytes damaged{'7', 'F', 'P', 'R'};
        damaged.resize(600, 0xEE);
        auto bad = tree_fixture({{"setup2.xml", text("<SSetupData/>")}, {"x64/bad.rpf", damaged}});
        write_file(root / "SandLoader/mods/update/x64/dlcpacks/good/dlc.rpf", good);
        write_file(root / "SandLoader/mods/update/x64/dlcpacks/bad/dlc.rpf", bad);
        fs::copy_file(argv[1], root / "SandLoader.asi", fs::copy_options::overwrite_existing);
        write_file(root / "SandLoader.log", {});
        CHECK(LoadLibraryW((root / "SandLoader.asi").c_str()));
        std::string log;
        auto refresh = [&] {
            auto bytes = sandloader::read_loose(root / "SandLoader.log");
            log.assign(bytes.begin(), bytes.end());
        };
        for (unsigned attempt = 0; attempt < 400 && log.find("SL100 ready:") == std::string::npos; ++attempt) {
            Sleep(10);
            refresh();
        }
        CHECK(log.find("SL100 ready:") != std::string::npos && log.find("STARTUP mode=Enhanced") != std::string::npos);
        CHECK(log.find("SL500 REBUILT archive=update/x64/dlcpacks/good/dlc.rpf mod=Loose files reason=OPEN tables") !=
              std::string::npos);
        CHECK(
            log.find(
                "WARN  SL590 REBUILT archive=update/x64/dlcpacks/bad/dlc.rpf mod=Loose files withheld: x64/bad.rpf") !=
            std::string::npos);
        fs::path rebuilt;
        for (const auto& entry : fs::recursive_directory_iterator(root / "SandLoader/cache/rebuilt"))
            if (entry.path().filename() == "dlc.rpf") rebuilt = entry.path();
        CHECK(!rebuilt.empty());
        // The game path opens the rebuilt archive; its attributes report the rebuilt size (the NG key depends on it).
        auto game_path = root / "update/x64/dlcpacks/good/dlc.rpf";
        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        CHECK(GetFileAttributesExW(game_path.c_str(), GetFileExInfoStandard, &attributes));
        CHECK((std::uint64_t(attributes.nFileSizeHigh) << 32 | attributes.nFileSizeLow) == fs::file_size(rebuilt));
        auto visible = hooked_read(game_path);
        CHECK(visible == sandloader::read_loose(rebuilt) && visible != good);
        write_file(root / "observed-dlc.rpf", visible);
        auto crypto = sandloader::Crypto::load(root / "SandLoader.keys");
        sandloader::ArchiveFile archive(root / "observed-dlc.rpf");
        auto toc = sandloader::read_toc(archive, 0, &crypto, "dlc.rpf", archive.size());
        CHECK(toc.encryption == sandloader::rpf_ng);
        CHECK(sandloader::read_binary(archive, toc, *toc.find("setup2.xml"), 0, &crypto) == text("<SSetupData/>"));
        auto a = toc.entries[*toc.find("x64/a.rpf")];
        auto inner = sandloader::read_toc(archive, a.offset(), &crypto, "a.rpf", a.size);
        CHECK(inner.encryption == sandloader::rpf_ng);
        CHECK(sandloader::read_binary(archive, inner, *inner.find("file.bin"), a.offset(), &crypto) == Bytes(900, 'F'));
        refresh();
        CHECK(log.find("SL501 REBUILT archive=update/x64/dlcpacks/good/dlc.rpf requested by the game") !=
              std::string::npos);
        // The withheld archive is not served: the game sees no file (it is not a stock archive) and no registration.
        auto bad_path = root / "update/x64/dlcpacks/bad/dlc.rpf";
        CHECK(GetFileAttributesW(bad_path.c_str()) == INVALID_FILE_ATTRIBUTES);
        CHECK(CreateFileW(bad_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr) ==
              INVALID_HANDLE_VALUE);
        // (Loose-only DLC discovery leaves update.rpf unwatched, as recovered; sandloader_rebuild reads the dlclist.)
        CHECK(log.find("XML DLC added uri=dlcpacks:/good/") != std::string::npos &&
              log.find("dlcpacks:/bad/") == std::string::npos);
        // The mod's own file is untouched (read through a hard link: its own path ends with the redirected suffix).
        auto physical = root / "physical-good.bin";
        fs::remove(physical);
        fs::create_hard_link(root / "SandLoader/mods/update/x64/dlcpacks/good/dlc.rpf", physical);
        CHECK(sandloader::read_loose(physical) == good);
        fs::remove(physical);
        std::cout << "rebuilt OPEN archive served on Enhanced, failed one withheld\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
