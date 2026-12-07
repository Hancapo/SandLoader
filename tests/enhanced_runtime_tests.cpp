#include <windows.h>
#include <winternl.h>
#include "fixtures.hpp"
#include <iostream>
#include <random>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
extern "C" __declspec(dllimport) NTSTATUS NTAPI NtQueryInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG,
                                                                       FILE_INFORMATION_CLASS);
sandloader::fs::path startup_loader, startup_archive;
std::uint64_t startup_size = 0;
extern "C" __declspec(dllexport) BOOL WINAPI LoadSandLoaderAtStartup() {
    if (!LoadLibraryW(startup_loader.c_str())) return FALSE;
    auto file = CreateFileW(startup_archive.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    LARGE_INTEGER size{};
    IO_STATUS_BLOCK io{};
    std::uint64_t standard[3]{};
    auto valid = GetFileSizeEx(file, &size) && static_cast<std::uint64_t>(size.QuadPart) == startup_size;
    valid =
        valid &&
        NtQueryInformationFile(file, &io, standard, sizeof(standard), static_cast<FILE_INFORMATION_CLASS>(5)) == 0 &&
        standard[1] == startup_size;
    CloseHandle(file);
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    return valid && GetFileAttributesExW(startup_archive.c_str(), GetFileExInfoStandard, &attributes) &&
           ((std::uint64_t(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow) == startup_size;
}
int wmain(int argc, wchar_t** argv) {
    try {
        CHECK(argc == 3);
        wchar_t executable[32768]{};
        CHECK(GetModuleFileNameW(nullptr, executable, 32768));
        auto root = sandloader::fs::path(executable).parent_path();
        write_test_crypto(root);
        auto module_root = root / "loader";
        sandloader::fs::create_directories(module_root);
        auto loader = module_root / "SandLoader.asi";
        sandloader::fs::copy_file(argv[1], loader, sandloader::fs::copy_options::overwrite_existing);
        const std::string ui_config = "[Experimental]\r\nLoadingScreenProgress=1\r\n[Log]\r\nLevel=debug\r\n";
        write_file(module_root / "SandLoader.ini", sandloader::Bytes(ui_config.begin(), ui_config.end()));
        auto disk = fixture({{"file.bin", sandloader::Bytes(8, 'O')}});
        write_file(root / "outer.rpf", disk);
        sandloader::fs::remove(root / "GTA5_Enhanced.exe");
        sandloader::Bytes cache(512);
        cache[0] = 'H';
        cache[1] = 'S';
        cache[2] = 'H';
        cache[3] = 'R';
        cache[16] = 1;
        std::copy_n(disk.begin(), 80, cache.begin() + 64);
        if (sandloader::fs::exists(root / "rpf.cache"))
            CHECK(SetFileAttributesW((root / "rpf.cache").c_str(), FILE_ATTRIBUTE_NORMAL));
        write_file(root / "rpf.cache", cache);
        CHECK(SetFileAttributesW((root / "rpf.cache").c_str(), FILE_ATTRIBUTE_HIDDEN));
        sandloader::Bytes grown(1536);
        std::mt19937 random(82);
        for (auto& b : grown) b = static_cast<std::uint8_t>(random());
        write_file(root / "SandLoader/mods/outer.rpf/file.bin", grown);
        const std::string launch_config = "-windowed ";
        write_file(root / "commandline.txt", sandloader::Bytes(launch_config.begin(), launch_config.end()));
        // Reads inside the loader's own patch directories are never rerouted to the patched cache: a live session's
        // cache under SandLoader/cache and the %LOCALAPPDATA%/SandLoader/cache fallback. The old .tmp is an ordinary path.
        auto local = root / "local";
        sandloader::fs::remove_all(local);
        CHECK(SetEnvironmentVariableW(L"LOCALAPPDATA", local.c_str()));
        for (auto old : {"SandLoader", ".tmp", "SandLoader.live"}) sandloader::fs::remove_all(module_root / old);
        auto session = std::to_wstring(GetCurrentProcessId()) + L"-1";
        auto live_cache = module_root / "SandLoader/cache/live" / session / "1/SandLoader/cache/rpf.cache";
        auto fallback_cache = local / "SandLoader/cache/rpf.cache", old_cache = module_root / ".tmp/rpf.cache";
        write_file(live_cache, sandloader::Bytes(512, 'T'));
        write_file(fallback_cache, sandloader::Bytes(512, 'L'));
        write_file(old_cache, sandloader::Bytes(512, 'O'));
        // Stale live sessions (an exited owner) in the new and the old live folder are removed after startup.
        auto stale = module_root / "SandLoader/cache/live/4294967280-1", old_live = module_root / "SandLoader.live";
        write_file(stale / "files/a.bin", {'a'});
        write_file(old_live / "4294967280-2/1/b.bin", {'b'});
        auto early = CreateFileW((root / "rpf.cache").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0,
                                 nullptr);
        startup_loader = loader;
        startup_archive = root / "outer.rpf";
        startup_size = disk.size();
        write_file(module_root / "SandLoader.log", {});
        CHECK(early != INVALID_HANDLE_VALUE);
        CHECK(LoadLibraryW(argv[2]));
        auto command_file = sandloader::read_loose(root / "commandline.txt");
        CHECK(std::string(command_file.begin(), command_file.end()) == "-windowed -forcewin32\r\n");
        sandloader::Bytes visible(512);
        DWORD read = 0;
        bool redirected = false;
        for (unsigned i = 0; i < 100; ++i) {
            auto file = CreateFileW((root / "rpf.cache").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    0, nullptr);
            CHECK(file != INVALID_HANDLE_VALUE);
            CHECK(ReadFile(file, visible.data(), 512, &read, nullptr));
            if (visible != cache) {
                wchar_t opened[32768]{};
                auto length = GetFinalPathNameByHandleW(file, opened, 32768, FILE_NAME_NORMALIZED);
                CHECK(length && length < 32768);
                CHECK(sandloader::normalize(sandloader::fs::path(opened).generic_string())
                          .ends_with(
                              sandloader::normalize((module_root / "SandLoader/cache/rpf.cache").generic_string())));
            }
            CloseHandle(file);
            if (visible != cache) {
                redirected = true;
                break;
            }
            Sleep(50);
        }
        CHECK(redirected && read == 512);
        // Any spelling of the patch directory: case, slashes and the \\?\ prefix do not matter.
        auto spelled = L"\\\\?\\" + module_root.wstring() + L"\\SANDLOADER\\Cache\\LIVE\\" + session +
                       L"\\1\\SandLoader\\cache\\RPF.CACHE";
        struct Read {
            std::wstring path;
            sandloader::Bytes expected;
        };
        for (const auto& [path, expected] : std::vector<Read>{{live_cache.wstring(), sandloader::Bytes(512, 'T')},
                                                              {spelled, sandloader::Bytes(512, 'T')},
                                                              {fallback_cache.wstring(), sandloader::Bytes(512, 'L')},
                                                              {old_cache.wstring(), visible}})
            for (unsigned api = 0; api < 3; ++api) {
                auto file =
                    api == 0 ? CreateFileA(sandloader::fs::path(path).string().c_str(), GENERIC_READ, FILE_SHARE_READ,
                                           nullptr, OPEN_EXISTING, 0, nullptr)
                    : api == 1
                        ? CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr)
                        : CreateFile2(path.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
                CHECK(file != INVALID_HANDLE_VALUE);
                sandloader::Bytes bytes(512);
                CHECK(ReadFile(file, bytes.data(), 512, &read, nullptr) && read == 512);
                CHECK(CloseHandle(file));
                CHECK(bytes == expected);
            }
        bool cleaned = false;
        for (unsigned i = 0; i < 200 && !cleaned; ++i) {
            cleaned = !sandloader::fs::exists(stale) && !sandloader::fs::exists(old_live);
            if (!cleaned) Sleep(50);
        }
        CHECK(cleaned && sandloader::fs::exists(live_cache));
        for (bool ansi : {false, true}) {
            auto flags = ansi ? GetFileAttributesA((root / "rpf.cache").string().c_str())
                              : GetFileAttributesW((root / "rpf.cache").c_str());
            CHECK(flags != INVALID_FILE_ATTRIBUTES && (flags & FILE_ATTRIBUTE_HIDDEN) != 0);
        }
        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        CHECK(GetFileAttributesExW((root / "rpf.cache").c_str(), GetFileExInfoStandard, &attributes));
        CHECK((attributes.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0);
        for (bool create2 : {false, true}) {
            auto file = create2 ? CreateFile2((root / "rpf.cache").c_str(), GENERIC_READ, FILE_SHARE_READ,
                                              OPEN_EXISTING, nullptr)
                                : CreateFileA((root / "rpf.cache").string().c_str(), GENERIC_READ, FILE_SHARE_READ,
                                              nullptr, OPEN_EXISTING, 0, nullptr);
            CHECK(file != INVALID_HANDLE_VALUE);
            sandloader::Bytes patched(512);
            CHECK(ReadFile(file, patched.data(), 512, &read, nullptr) && read == 512);
            CHECK(CloseHandle(file));
            CHECK(patched == visible);
        }
        CHECK(GetFileAttributesExA((root / "rpf.cache").string().c_str(), GetFileExInfoStandard, &attributes));
        CHECK((attributes.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0);
        std::wstring nt_path = L"\\??\\" + (root / "rpf.cache").wstring();
        UNICODE_STRING name{};
        name.Buffer = nt_path.data();
        name.Length = static_cast<USHORT>(nt_path.size() * sizeof(wchar_t));
        name.MaximumLength = name.Length + sizeof(wchar_t);
        OBJECT_ATTRIBUTES attr{};
        attr.Length = sizeof(attr);
        attr.ObjectName = &name;
        attr.Attributes = OBJ_CASE_INSENSITIVE;
        for (bool create : {false, true}) {
            HANDLE native = INVALID_HANDLE_VALUE;
            IO_STATUS_BLOCK io{};
            auto status =
                create ? NtCreateFile(&native, GENERIC_READ | SYNCHRONIZE, &attr, &io, nullptr, FILE_ATTRIBUTE_NORMAL,
                                      FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0)
                       : NtOpenFile(&native, GENERIC_READ | SYNCHRONIZE, &attr, &io, FILE_SHARE_READ,
                                    FILE_SYNCHRONOUS_IO_NONALERT);
            CHECK(status == 0);
            sandloader::Bytes original(512);
            CHECK(ReadFile(native, original.data(), 512, &read, nullptr) && read == 512);
            CHECK(CloseHandle(native));
            CHECK(original == cache);
        }
        CHECK(SetFileAttributesW((root / "rpf.cache").c_str(), FILE_ATTRIBUTE_NORMAL));
        sandloader::Bytes early_bytes(512);
        CHECK(ReadFile(early, early_bytes.data(), 512, &read, nullptr));
        CHECK(early_bytes == cache);
        CloseHandle(early);
        CHECK(std::wstring(GetCommandLineW()).find(L"-forcewin32") != std::wstring::npos);
        CHECK(std::string(GetCommandLineA()).find("-forcewin32") != std::string::npos);
        auto& peb_command = NtCurrentTeb()->ProcessEnvironmentBlock->ProcessParameters->CommandLine;
        CHECK(std::wstring(peb_command.Buffer, peb_command.Length / 2).find(L"-forcewin32") != std::wstring::npos);
        auto file = CreateFileW((root / "outer.rpf").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0,
                                nullptr);
        CHECK(file != INVALID_HANDLE_VALUE);
        LARGE_INTEGER size{};
        CHECK(GetFileSizeEx(file, &size));
        CHECK(size.QuadPart == static_cast<LONGLONG>(disk.size()));
        auto e = visible.data() + 64 + 32;
        unsigned length = e[2] | unsigned(e[3]) << 8 | unsigned(e[4]) << 16;
        LARGE_INTEGER offset{};
        offset.QuadPart = std::uint64_t(e[5] | unsigned(e[6]) << 8 | unsigned(e[7]) << 16) * 512;
        CHECK(offset.QuadPart >= static_cast<LONGLONG>(disk.size()));
        CHECK(SetFilePointerEx(file, offset, nullptr, FILE_BEGIN));
        sandloader::Bytes payload(length);
        CHECK(ReadFile(file, payload.data(), length, &read, nullptr) && read == length);
        CloseHandle(file);
        CHECK(sandloader::inflate_raw(payload, grown.size()) == grown);
        auto log_bytes = sandloader::read_loose(module_root / "SandLoader.log");
        std::string detailed_log(log_bytes.begin(), log_bytes.end());
        for (auto text :
             {"STARTUP mode=Enhanced", "COMMANDLINE forcewin32 added", "CACHE lookup", "CACHE committed", "ROUTE cache",
              "SL300 CLEANUP live sessions removed=1", "UI native progress skipped: unsupported executable identity"})
            CHECK(detailed_log.find(text) != std::string::npos);
        std::cout << "Enhanced committed-cache redirect (not inside SandLoader/cache or its fallback), early-cache "
                     "handle, command line, "
                     "live session cleanup and appended archive reads passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
