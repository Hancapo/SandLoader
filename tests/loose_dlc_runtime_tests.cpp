#include <windows.h>
#include "fixtures.hpp"
#include "sandloader/crypto.hpp"
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace fs = sandloader::fs;
using sandloader::Bytes;
// The fixture executable plays the game: SandLoader.asi beside it builds the unpacked pack, and hooked opens of the
// never-existing update/x64/dlcpacks/loose/dlc.rpf must return the generated archive.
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
int wmain(int argc, wchar_t** argv) {
    try {
        CHECK(argc == 2);
        wchar_t executable[32768]{};
        CHECK(GetModuleFileNameW(nullptr, executable, 32768));
        auto root = fs::path(executable).parent_path();
        for (auto name : {"SandLoader", "SandLoader.keys", "update", "mods"}) fs::remove_all(root / name);
        fs::remove(root / "SandLoader.ini");
        fs::create_directories(root / "SandLoader.keys");
        for (auto name : {"aes.bin", "ng-decrypt.bin", "ng-encrypt.bin"})
            fs::copy_file(fs::current_path() / "crypto-fixtures/SandLoader.keys" / name,
                          root / "SandLoader.keys" / name);
        const std::string stock_dlc = "<Paths>\n</Paths>",
                          config = "<PoolName>FragmentStore</PoolName><PoolSize value=\"1\"/>";
        auto update = update_fixture(stock_dlc, config);
        write_file(root / "update/update.rpf", update);
        auto pack = root / "SandLoader/mods/update/x64/dlcpacks/loose/dlc.rpf";
        const std::string setup = "<SSetupData><deviceName>dlc_loose</deviceName></SSetupData>";
        write_file(pack / "setup2.xml", Bytes(setup.begin(), setup.end()));
        write_file(pack / "content.xml", Bytes{'<', 'x', '/', '>'});
        write_file(pack / "x64/a.rpf/file.bin", Bytes(900, 'F'));
        CHECK(!fs::exists(root / "update/x64/dlcpacks/loose/dlc.rpf"));
        // Files left in the old mods folder are neither read nor reported while SandLoader/mods has content.
        write_file(root / "mods/old.rpf/file.bin", Bytes{'O'});
        fs::copy_file(argv[1], root / "SandLoader.asi", fs::copy_options::overwrite_existing);
        write_file(root / "SandLoader.log", {});
        CHECK(LoadLibraryW((root / "SandLoader.asi").c_str()));
        std::string log;
        for (unsigned attempt = 0; attempt < 400 && log.find("SL100 ready:") == std::string::npos; ++attempt) {
            Sleep(10);
            auto bytes = sandloader::read_loose(root / "SandLoader.log");
            log.assign(bytes.begin(), bytes.end());
        }
        CHECK(log.find("SL100 ready:") != std::string::npos);
        CHECK(log.find("SL104 LOOSE DLC pack=loose archive=update/x64/dlcpacks/loose/dlc.rpf files=3") !=
              std::string::npos);
        CHECK(log.find("SL105 LOOSE DLC ready pack=loose") != std::string::npos &&
              log.find("loose_dlc=1") != std::string::npos);
        CHECK(log.find("SL199") == std::string::npos);
        fs::path generated;
        for (const auto& entry : fs::recursive_directory_iterator(root / "SandLoader/cache/loosedlc"))
            if (entry.path().filename() == "dlc.rpf") generated = entry.path();
        CHECK(!generated.empty());
        auto game_path = root / "update/x64/dlcpacks/loose/dlc.rpf";
        CHECK(GetFileAttributesW(game_path.c_str()) != INVALID_FILE_ATTRIBUTES);
        auto visible = hooked_read(game_path);
        CHECK(visible == sandloader::read_loose(generated));
        write_file(root / "observed-dlc.rpf", visible);
        auto crypto = sandloader::Crypto::load(root / "SandLoader.keys");
        sandloader::ArchiveFile archive(root / "observed-dlc.rpf");
        auto toc = sandloader::read_toc(archive, 0, &crypto, "dlc.rpf", archive.size());
        CHECK(sandloader::read_binary(archive, toc, *toc.find("setup2.xml"), 0, &crypto) ==
              Bytes(setup.begin(), setup.end()));
        auto nested = toc.entries[*toc.find("x64/a.rpf")];
        auto inner = sandloader::read_toc(archive, nested.offset(), &crypto, "a.rpf", nested.length());
        CHECK(sandloader::read_binary(archive, inner, *inner.find("file.bin"), nested.offset(), &crypto) ==
              Bytes(900, 'F'));
        // Loose-only discovery watches update.rpf, so the generated dlclist reaches the game's reads.
        write_file(root / "observed-update.rpf", hooked_read(root / "update/update.rpf"));
        sandloader::ArchiveFile observed(root / "observed-update.rpf");
        auto update_toc = sandloader::read_toc(observed, 0);
        auto dlc = sandloader::read_binary(observed, update_toc, *update_toc.find("common/data/dlclist.xml"));
        CHECK(std::string(dlc.begin(), dlc.end()) == "<Paths>\n\t\t<Item>dlcpacks:/loose/</Item>\r\n</Paths>");
        // The stock archive itself is untouched (read through an unwatched hard link).
        auto physical = root / "physical-update.bin";
        fs::remove(physical);
        fs::create_hard_link(root / "update/update.rpf", physical);
        CHECK(sandloader::read_loose(physical) == update);
        fs::remove(physical);
        std::cout << "loose DLC runtime redirect passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
