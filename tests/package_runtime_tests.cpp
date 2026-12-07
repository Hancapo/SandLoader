#include <windows.h>
#include <winternl.h>
#include "fixtures.hpp"
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
void text_file(const sandloader::fs::path& path, std::string_view text) {
    write_file(path, sandloader::Bytes(text.begin(), text.end()));
}
int main(int argc, char** argv) {
    try {
        CHECK(argc == 3);
        wchar_t executable[32768]{};
        CHECK(GetModuleFileNameW(nullptr, executable, 32768));
        auto root = sandloader::fs::path(executable).parent_path();
        bool failing = std::string_view(argv[2]) == "failure";
        write_test_crypto(root);
        auto stock = fixture({{"file.bin", sandloader::Bytes(8, 'S')}});
        auto whole = fixture({{"extra.bin", sandloader::Bytes(1024, 'E')}, {"file.bin", sandloader::Bytes(8, 'W')}});
        write_file(root / "outer.rpf", stock);
        sandloader::Bytes cache(2048);
        cache[0] = 'H';
        cache[1] = 'S';
        cache[2] = 'H';
        cache[3] = 'R';
        cache[16] = 1;
        std::copy_n(stock.begin(), 512, cache.begin() + 64);
        write_file(root / "rpf.cache", cache);
        text_file(root / "SandLoader/mods/Whole/mod.json", R"({"name":"Whole Archive","types":["graphics"]})");
        text_file(root / "SandLoader/mods/Inner/mod.json", R"({"name":"Inner Override"})");
        write_file(root / "SandLoader/mods/Whole/outer.rpf", failing ? sandloader::Bytes(64, '!') : whole);
        write_file(root / "SandLoader/mods/Inner/outer.rpf/file.bin", sandloader::Bytes(256, 'H'));
        auto install = root / "loader";
        // Composition of OPEN fixtures on Enhanced, as the game would only read them with an in-game OPEN reader.
        text_file(install / "SandLoader.ini", "[Log]\nLevel=debug\n[Loader]\nRebuildOpenArchives=0\n[Mod:Whole]"
                                              "\nPriority=10\n[Mod:Inner]\nPriority=20\nVisualSettingsEnabled=0\n");
        sandloader::fs::copy_file(sandloader::fs::path(argv[1]), install / "SandLoader.asi",
                                  sandloader::fs::copy_options::overwrite_existing);
        auto loader = LoadLibraryW((install / "SandLoader.asi").c_str());
        CHECK(loader);
        // This open must wait for composition, including when it will fall back to stock.
        for (unsigned api = 0; api < 5; ++api) {
            auto path = root / "outer.rpf";
            HANDLE handle =
                api == 0 ? CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr)
                : api == 1 ? CreateFileA(path.string().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                         0, nullptr)
                : api == 2 ? CreateFile2(path.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr)
                           : INVALID_HANDLE_VALUE;
            if (api >= 3) {
                auto nt_path = L"\\??\\" + path.wstring();
                UNICODE_STRING name{};
                name.Buffer = nt_path.data();
                name.Length = static_cast<USHORT>(nt_path.size() * 2);
                name.MaximumLength = name.Length + 2;
                OBJECT_ATTRIBUTES attr{};
                attr.Length = sizeof(attr);
                attr.ObjectName = &name;
                attr.Attributes = OBJ_CASE_INSENSITIVE;
                IO_STATUS_BLOCK io{};
                auto status = api == 3 ? NtCreateFile(&handle, GENERIC_READ | SYNCHRONIZE, &attr, &io, nullptr,
                                                      FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                                                      FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0)
                                       : NtOpenFile(&handle, GENERIC_READ | SYNCHRONIZE, &attr, &io, FILE_SHARE_READ,
                                                    FILE_SYNCHRONOUS_IO_NONALERT);
                CHECK(status == 0);
            }
            CHECK(handle != INVALID_HANDLE_VALUE);
            sandloader::Bytes visible(16384);
            DWORD read = 0;
            CHECK(ReadFile(handle, visible.data(), static_cast<DWORD>(visible.size()), &read, nullptr));
            CHECK(CloseHandle(handle));
            visible.resize(read);
            write_file(root / "visible.bin", visible);
            sandloader::ArchiveFile file(root / "visible.bin");
            auto toc = sandloader::read_toc(file, 0);
            CHECK(sandloader::read_binary(file, toc, *toc.find("file.bin")) ==
                  sandloader::Bytes(failing ? 8 : 256, failing ? 'S' : 'H'));
            CHECK(bool(toc.find("extra.bin")) == !failing);
        }
        auto log = sandloader::read_loose(install / "SandLoader.log");
        auto log_text = std::string(log.begin(), log.end());
        CHECK(log_text.find("INFO  SL101 MOD folder=Inner name=Inner Override") != std::string::npos);
        // The obsolete key is reported once for its package and otherwise ignored (Inner still applies above).
        CHECK(log_text.find("INFO  SL108 MOD Inner VisualSettingsEnabled is no longer used; ignored") !=
              std::string::npos);
        CHECK(log_text.find("SL108 MOD Whole") == std::string::npos);
        if (failing) CHECK(log_text.find("reason=composition_failed") != std::string::npos);
        std::cout << "Package runtime " << argv[2] << " passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
