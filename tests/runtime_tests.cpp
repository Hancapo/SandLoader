#include <windows.h>
#include <winternl.h>

#include "sandloader/rpf.hpp"
#include <iostream>
#include <stdexcept>
#include <random>
#include <algorithm>
#include <atomic>
#include "import_probe.hpp"
#include "fixtures.hpp"

extern "C" __declspec(dllimport) NTSTATUS NTAPI NtQueryInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG,
                                                                       FILE_INFORMATION_CLASS);
extern "C" __declspec(dllimport) NTSTATUS NTAPI NtCreateSection(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
                                                                PLARGE_INTEGER, ULONG, ULONG, HANDLE);
extern "C" __declspec(dllimport) NTSTATUS NTAPI ZwCreateSection(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
                                                                PLARGE_INTEGER, ULONG, ULONG, HANDLE);

#define CHECK(expression)                                                                                              \
    do {                                                                                                               \
        if (!(expression)) throw std::runtime_error(#expression);                                                      \
    } while (false)
BOOL WINAPI reject_log_write(HANDLE, LPCVOID, DWORD, LPDWORD written, LPOVERLAPPED) {
    if (written) *written = 0;
    SetLastError(ERROR_DISK_FULL);
    return FALSE;
}
std::atomic<ULONGLONG> logging_tick{0};
ULONGLONG WINAPI logging_clock() { return logging_tick.load(); }
BOOL WINAPI reject_physical_read(HANDLE, LPVOID, DWORD, LPDWORD count, LPOVERLAPPED) {
    if (count) *count = 0;
    SetLastError(ERROR_CRC);
    return FALSE;
}
using ReadApi = BOOL(WINAPI*)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
ReadApi observed_read = nullptr;
LPDWORD observed_count = nullptr;
DWORD observer_thread = 0;
decltype(&WideCharToMultiByte) observed_narrow = nullptr;
std::vector<UINT> narrow_code_pages;
std::vector<std::string> narrow_outputs;
int WINAPI observe_narrow(UINT page, DWORD flags, LPCWCH input, int input_count, LPSTR output, int capacity,
                          LPCCH default_char, LPBOOL used_default) {
    auto count = observed_narrow(page, flags, input, input_count, output, capacity, default_char, used_default);
    if (GetCurrentThreadId() == observer_thread) {
        narrow_code_pages.push_back(page);
        if (output && count > 0) narrow_outputs.emplace_back(output, count);
    }
    return count;
}
BOOL WINAPI observe_read(HANDLE file, LPVOID buffer, DWORD length, LPDWORD count, LPOVERLAPPED operation) {
    if (GetCurrentThreadId() == observer_thread) observed_count = count;
    // Test the forwarding contract without passing an invalid synchronous call to Windows.
    if (!count && !operation) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return observed_read(file, buffer, length, count, operation);
}
struct ReadProbe {
    ImportProbe probe;
    explicit ReadProbe(HMODULE module) : probe(module, "ReadFile") {
        observer_thread = GetCurrentThreadId();
        observed_read = reinterpret_cast<ReadApi>(probe.original);
        probe.replace(reinterpret_cast<void*>(&observe_read));
    }
};
LPCWSTR startup_loader = nullptr;
sandloader::fs::path startup_redirect;
sandloader::fs::path startup_cache;
sandloader::fs::path startup_archive_path;
HANDLE startup_archive = INVALID_HANDLE_VALUE;
HMODULE loaded_sandloader = nullptr;
extern "C" __declspec(dllexport) BOOL WINAPI LoadSandLoaderAtStartup() {
    loaded_sandloader = LoadLibraryW(startup_loader);
    if (!loaded_sandloader) return FALSE;
    auto file =
        CreateFileW(startup_redirect.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    char bytes[8]{};
    DWORD count = 0;
    auto success = ReadFile(file, bytes, 8, &count, nullptr);
    CloseHandle(file);
    if (!success || count != 8 || std::string_view(bytes, 8) != "REDIRECT") return FALSE;
    file = CreateFileW(startup_cache.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    success = ReadFile(file, bytes, 8, &count, nullptr);
    CloseHandle(file);
    if (!success || count != 8 || std::string_view(bytes, 8) != "CACHE___") return FALSE;
    startup_archive =
        CreateFileW(startup_archive_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    return startup_archive != INVALID_HANDLE_VALUE;
}
void write(const sandloader::fs::path& path, const sandloader::Bytes& bytes) {
    sandloader::fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    CHECK(out.good());
}
void path_limits() {
    auto request = [](std::size_t size, bool native, bool multibyte) {
        std::wstring prefix = native ? L"\\??\\C:\\" : L"C:\\", suffix = L"runtime-redirect.rpf";
        auto remaining = size - prefix.size() - suffix.size();
        if (multibyte)
            return prefix + std::wstring(remaining / 3, L'\u6587') + std::wstring(remaining % 3, L'x') + suffix;
        return prefix + std::wstring(remaining, L'x') + suffix;
    };
    auto read_redirect = [](HANDLE file) {
        CHECK(file != INVALID_HANDLE_VALUE);
        char bytes[8]{};
        DWORD count = 0;
        CHECK(ReadFile(file, bytes, 8, &count, nullptr) && count == 8 && std::string_view(bytes, 8) == "REDIRECT");
        CHECK(CloseHandle(file));
    };
    for (auto size : {510u, 511u})
        for (bool create2 : {false, true}) {
            auto path = request(size, false, true);
            auto file =
                create2 ? CreateFile2(path.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr)
                        : CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            if (size == 510)
                read_redirect(file);
            else
                CHECK(file == INVALID_HANDLE_VALUE);
        }
    for (auto size : {1022u, 1023u}) {
        auto path = request(size, false, true);
        WIN32_FILE_ATTRIBUTE_DATA data{};
        CHECK((GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) == (size == 1022));
        CHECK(bool(GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) == (size == 1022));
    }
    for (bool multibyte : {false, true})
        for (bool over : {false, true})
            for (bool create : {false, true}) {
                auto path = request((multibyte ? 1199u : 1000u) + unsigned(over), true, multibyte);
                UNICODE_STRING name{};
                name.Buffer = path.data();
                name.Length = static_cast<USHORT>(path.size() * 2);
                name.MaximumLength = name.Length + 2;
                OBJECT_ATTRIBUTES attr{};
                InitializeObjectAttributes(&attr, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
                IO_STATUS_BLOCK io{};
                HANDLE file = INVALID_HANDLE_VALUE;
                auto status =
                    create ? NtCreateFile(&file, GENERIC_READ | SYNCHRONIZE, &attr, &io, nullptr, FILE_ATTRIBUTE_NORMAL,
                                          FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0)
                           : NtOpenFile(&file, GENERIC_READ | SYNCHRONIZE, &attr, &io, FILE_SHARE_READ,
                                        FILE_SYNCHRONOUS_IO_NONALERT);
                CHECK((status == 0) == !over);
                if (!over) read_redirect(file);
            }
}
void counted_native_paths(const sandloader::fs::path& root) {
    for (unsigned variant = 0; variant < 4; ++variant)
        for (bool create : {false, true}) {
            auto path = L"\\??\\" + (root / (variant == 1 ? "missing.bin" : "runtime-redirect.rpf")).wstring();
            path.push_back(L'\0');
            path += variant == 2   ? std::wstring(1000, L'x')
                    : variant == 3 ? std::wstring(500, L'\u6587')
                                   : L"runtime-redirect.rpf";
            UNICODE_STRING name{};
            name.Buffer = path.data();
            name.Length = static_cast<USHORT>(path.size() * 2);
            name.MaximumLength = name.Length + 2;
            OBJECT_ATTRIBUTES attr{};
            InitializeObjectAttributes(&attr, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
            const auto original_name = name;
            IO_STATUS_BLOCK io{};
            HANDLE file = INVALID_HANDLE_VALUE;
            auto status =
                create ? NtCreateFile(&file, GENERIC_READ | SYNCHRONIZE, &attr, &io, nullptr, FILE_ATTRIBUTE_NORMAL,
                                      FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0)
                       : NtOpenFile(&file, GENERIC_READ | SYNCHRONIZE, &attr, &io, FILE_SHARE_READ,
                                    FILE_SYNCHRONOUS_IO_NONALERT);
            CHECK((status == 0) == (variant == 0));
            CHECK(name.Buffer == original_name.Buffer && name.Length == original_name.Length &&
                  name.MaximumLength == original_name.MaximumLength);
            if (variant == 0) {
                char bytes[8]{};
                DWORD count = 0;
                CHECK(ReadFile(file, bytes, 8, &count, nullptr) && count == 8 &&
                      std::string_view(bytes, 8) == "REDIRECT");
                CHECK(CloseHandle(file));
            }
        }
}
int wmain(int argc, wchar_t** argv) {
    try {
        CHECK(argc == 4);
        wchar_t executable[32768];
        CHECK(GetModuleFileNameW(nullptr, executable, 32768));
        auto root = sandloader::fs::path(executable).parent_path();
        write_test_crypto(root);
        write(root / "SandLoader/mods/runtime-redirect.rpf", {'R', 'E', 'D', 'I', 'R', 'E', 'C', 'T'});
        write(root / "SandLoader/mods/deep/only.rpf", {'R', 'E', 'D', 'I', 'R', 'E', 'C', 'T'});
        write(root / "SandLoader/mods/b.rpf", {'S', 'H', 'O', 'R', 'T', '_', '_', '_'});
        write(root / "SandLoader/mods/a24.rpf/b.rpf", {'L', 'O', 'N', 'G', '_', '_', '_', '_'});
        sandloader::Toc toc;
        toc.names = {0, 'f', 'i', 'l', 'e', '.', 'b', 'i', 'n', 0};
        toc.names.resize(16);
        sandloader::Entry directory;
        directory.kind = sandloader::EntryKind::directory;
        directory.first = 1;
        directory.count = 1;
        sandloader::Entry entry;
        entry.name = 1;
        entry.blocks = 1;
        entry.size = 4;
        toc.entries = {directory, entry};
        auto bytes = sandloader::encode_toc(toc);
        bytes.resize(1024);
        std::fill_n(bytes.begin() + 512, 4, 'A');
        write(root / "runtime-outer.rpf", bytes);
        sandloader::Bytes replacement(1500);
        std::mt19937 random(5721);
        for (auto& byte : replacement) byte = static_cast<std::uint8_t>(random());
        write(root / "SandLoader/mods/runtime-outer.rpf/file.bin", replacement);
        write(root / "runtime-fitting.rpf", bytes);
        write(root / "SandLoader/mods/runtime-fitting.rpf/file.bin", {'B'});
        // With no rehash, the last scanned of these two colliding keys wins.
        auto scan = sandloader::discover(root / "SandLoader/mods");
        CHECK(scan.redirects.size() == 4);
        std::string conflict_text;
        for (const auto& candidate : scan.overrides) {
            if (candidate.relative_path == "b.rpf") conflict_text = "SHORT___";
            if (candidate.relative_path == "a24.rpf/b.rpf") conflict_text = "LONG____";
        }
        CHECK(!conflict_text.empty());
        // This handle predates import patching and must remain untracked.
        HANDLE early = CreateFileW((root / "runtime-outer.rpf").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                   OPEN_EXISTING, 0, nullptr);
        CHECK(early != INVALID_HANDLE_VALUE);
        // The log and INI live beside the ASI, so run a fixture-local copy at debug level.
        static const auto loader_copy = (root / "SandLoader.asi").wstring();
        sandloader::fs::copy_file(argv[1], loader_copy, sandloader::fs::copy_options::overwrite_existing);
        const std::string debug_config = "[Log]\r\nLevel=debug\r\n";
        write(root / "SandLoader.ini", sandloader::Bytes(debug_config.begin(), debug_config.end()));
        write(root / "SandLoader.log", {});
        startup_loader = loader_copy.c_str();
        startup_redirect = root / "runtime-redirect.rpf";
        startup_cache = root / "runtime-legacy-rpf.cache";
        write(startup_cache, {'C', 'A', 'C', 'H', 'E', '_', '_', '_'});
        startup_archive_path = root / "runtime-outer.rpf";
        CHECK(LoadLibraryW(argv[3]));
        auto dll = loaded_sandloader;
        CHECK(dll);
        ImportProbe narrow_probe(dll, "WideCharToMultiByte");
        observed_narrow = reinterpret_cast<decltype(observed_narrow)>(narrow_probe.original);
        observer_thread = GetCurrentThreadId();
        narrow_probe.replace(reinterpret_cast<void*>(&observe_narrow));
        CHECK(sandloader::fs::path(argv[1]).extension() == L".asi");
        HANDLE redirect = INVALID_HANDLE_VALUE;
        for (unsigned i = 0; i < 200; ++i) {
            redirect = CreateFileW((root / "runtime-redirect.rpf").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                   OPEN_EXISTING, 0, nullptr);
            if (redirect != INVALID_HANDLE_VALUE) break;
            Sleep(25);
        }
        CHECK(redirect != INVALID_HANDLE_VALUE);
        char text[8]{};
        DWORD count = 0;
        CHECK(ReadFile(redirect, text, 8, &count, nullptr) && count == 8 && std::string(text, 8) == "REDIRECT");
        CloseHandle(redirect);
        for (auto suffix : {L"\\deep\\\\only.rpf", L"\\runtime-redirect.rpf\\"}) {
            auto query = root.wstring() + suffix;
            auto file = CreateFileW(query.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            CHECK(file == INVALID_HANDLE_VALUE);
            auto ansi = sandloader::fs::path(query).string();
            file = CreateFileA(ansi.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            CHECK(file == INVALID_HANDLE_VALUE);
        }
        auto unicode_request = root / L"\u6587" / "runtime-redirect.rpf";
        auto unicode_file =
            CreateFileW(unicode_request.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(unicode_file != INVALID_HANDLE_VALUE);
        CHECK(ReadFile(unicode_file, text, 8, &count, nullptr) && count == 8 && std::string(text, 8) == "REDIRECT");
        CHECK(CloseHandle(unicode_file));
        CHECK(std::any_of(narrow_outputs.begin(), narrow_outputs.end(),
                          [](const auto& output) { return output.find("\xe6\x96\x87") != std::string::npos; }));
        path_limits();
        counted_native_paths(root);
        auto conflict_path = root / "a24.rpf/b.rpf";
        HANDLE conflict =
            CreateFileW(conflict_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(conflict != INVALID_HANDLE_VALUE);
        CHECK(ReadFile(conflict, text, 8, &count, nullptr) && count == 8 && std::string(text, 8) == conflict_text);
        CloseHandle(conflict);
        conflict = CreateFileA(conflict_path.string().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0,
                               nullptr);
        CHECK(conflict != INVALID_HANDLE_VALUE);
        CHECK(ReadFile(conflict, text, 8, &count, nullptr) && count == 8 && std::string(text, 8) == conflict_text);
        CloseHandle(conflict);
        HANDLE late = CreateFileW((root / "runtime-outer.rpf").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, 0, nullptr);
        CHECK(late != INVALID_HANDLE_VALUE);
        LARGE_INTEGER physical_size{}, virtual_size{};
        CHECK(GetFileSizeEx(early, &physical_size));
        CHECK(GetFileSizeEx(late, &virtual_size));
        CHECK(physical_size.QuadPart == 1024 && virtual_size.QuadPart > physical_size.QuadPart);
        CHECK(virtual_size.QuadPart % 512 == 0);
        auto extended = bytes;
        extended.resize(1536, 0);
        write(root / "runtime-fitting.rpf", extended);
        auto fitting = CreateFileW((root / "runtime-fitting.rpf").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                   OPEN_EXISTING, 0, nullptr);
        CHECK(fitting != INVALID_HANDLE_VALUE);
        LARGE_INTEGER fitting_size{};
        CHECK(GetFileSizeEx(fitting, &fitting_size));
        CHECK(fitting_size.QuadPart == 1536);
        CloseHandle(fitting);
        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        CHECK(GetFileAttributesExA((root / "runtime-outer.rpf").string().c_str(), GetFileExInfoStandard, &attributes));
        CHECK(attributes.nFileSizeHigh == 0 && attributes.nFileSizeLow == 1024);
        CHECK(GetFileAttributesExW((root / "runtime-outer.rpf").c_str(), GetFileExInfoStandard, &attributes));
        CHECK((std::uint64_t(attributes.nFileSizeHigh) << 32 | attributes.nFileSizeLow) ==
              static_cast<std::uint64_t>(virtual_size.QuadPart));
        CHECK(GetFileAttributesW((root / "runtime-redirect.rpf").c_str()) != INVALID_FILE_ATTRIBUTES);
        CHECK(GetFileAttributesA((root / "runtime-redirect.rpf").string().c_str()) != INVALID_FILE_ATTRIBUTES);
        sandloader::Bytes old_toc(48), new_toc(48);
        {
            ReadProbe probe(dll);
            CHECK(!ReadFile(early, old_toc.data(), 1, nullptr, nullptr));
            CHECK(observed_count == nullptr && GetLastError() == ERROR_INVALID_PARAMETER);
            CHECK(ReadFile(early, old_toc.data(), 48, &count, nullptr) && count == 48);
            CHECK(observed_count == &count);
            CHECK(ReadFile(late, new_toc.data(), 48, &count, nullptr) && count == 48);
            CHECK(observed_count == &count);
            char byte{};
            CHECK(ReadFile(late, &byte, 1, nullptr, nullptr));
            CHECK(observed_count != nullptr);
            CHECK(ReadFile(late, nullptr, 0, nullptr, nullptr));
            CHECK(observed_count != nullptr);
            CHECK(ReadFile(late, nullptr, 0, &count, nullptr) && count == 0);
            CHECK(observed_count == &count);
        }
        CHECK(old_toc != new_toc);
        CREATEFILE2_EXTENDED_PARAMETERS create_parameters{};
        create_parameters.dwSize = sizeof(create_parameters);
        create_parameters.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
        auto created2 = CreateFile2((root / "runtime-outer.rpf").c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING,
                                    &create_parameters);
        CHECK(created2 != INVALID_HANDLE_VALUE);
        sandloader::Bytes created2_toc(48);
        CHECK(ReadFile(created2, created2_toc.data(), 48, &count, nullptr) && created2_toc == new_toc);
        CloseHandle(created2);
        for (auto api : {"CreateFileMappingW", "CreateFileMappingA", "NtCreateSection", "ZwCreateSection"}) {
            auto slot = import_slot(GetModuleHandleW(nullptr), api);
            CHECK(slot);
            HMODULE owner = nullptr;
            CHECK(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                         GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                     reinterpret_cast<LPCWSTR>(*slot), &owner));
            CHECK(owner == dll);
        }
        auto check_mapping = [&](HANDLE section) {
            CHECK(section);
            auto view = static_cast<const std::uint8_t*>(MapViewOfFile(section, FILE_MAP_READ, 0, 0, 48));
            CHECK(view);
            CHECK(std::equal(old_toc.begin(), old_toc.end(), view));
            CHECK(UnmapViewOfFile(view));
            CHECK(CloseHandle(section));
        };
        check_mapping(CreateFileMappingW(late, nullptr, PAGE_READONLY, 0, 0, nullptr));
        check_mapping(CreateFileMappingA(late, nullptr, PAGE_READONLY, 0, 0, nullptr));
        HANDLE section = nullptr;
        CHECK(NtCreateSection(&section, SECTION_MAP_READ, nullptr, nullptr, PAGE_READONLY, SEC_COMMIT, late) == 0);
        check_mapping(section);
        CHECK(ZwCreateSection(&section, SECTION_MAP_READ, nullptr, nullptr, PAGE_READONLY, SEC_COMMIT, late) == 0);
        check_mapping(section);
        sandloader::Bytes startup_toc(48);
        CHECK(ReadFile(startup_archive, startup_toc.data(), 48, &count, nullptr) && count == 48);
        CHECK(startup_toc == new_toc);
        CloseHandle(startup_archive);
        auto stored = std::uint32_t(new_toc[34]) | std::uint32_t(new_toc[35]) << 8 | std::uint32_t(new_toc[36]) << 16;
        auto blocks = std::uint32_t(new_toc[37]) | std::uint32_t(new_toc[38]) << 8 | std::uint32_t(new_toc[39]) << 16;
        LARGE_INTEGER position{};
        position.QuadPart = std::uint64_t(blocks) * 512;
        CHECK(SetFilePointerEx(late, position, nullptr, FILE_BEGIN));
        sandloader::Bytes payload(stored);
        CHECK(ReadFile(late, payload.data(), stored, &count, nullptr) && count == stored);
        CHECK(sandloader::inflate_raw(payload, replacement.size()) == replacement);
        LARGE_INTEGER cursor{}, zero{};
        CHECK(SetFilePointerEx(late, zero, &cursor, FILE_CURRENT));
        CHECK(cursor.QuadPart == position.QuadPart + stored);
        auto padding_length = virtual_size.QuadPart - cursor.QuadPart;
        CHECK(padding_length > 0 && padding_length < 512);
        sandloader::Bytes padding(static_cast<std::size_t>(padding_length), 0xcc);
        CHECK(ReadFile(late, padding.data(), static_cast<DWORD>(padding.size()), &count, nullptr));
        CHECK(count == padding.size() &&
              std::all_of(padding.begin(), padding.end(), [](auto byte) { return byte == 0; }));
        CHECK(SetFilePointerEx(late, zero, &cursor, FILE_CURRENT) && cursor.QuadPart == virtual_size.QuadPart);
        char past_end{};
        CHECK(ReadFile(late, &past_end, 1, &count, nullptr) && count == 0);
        HANDLE asynchronous = CreateFileW((root / "runtime-outer.rpf").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                          OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        CHECK(asynchronous != INVALID_HANDLE_VALUE);
        OVERLAPPED operation{};
        operation.Offset = static_cast<DWORD>(position.QuadPart);
        operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        CHECK(operation.hEvent);
        sandloader::Bytes async_payload(stored);
        count = 0;
        auto immediate = ReadFile(asynchronous, async_payload.data(), stored, &count, &operation);
        if (!immediate && GetLastError() == ERROR_IO_PENDING) {
            // Pending kernel reads intentionally receive no later overlay.
            auto completed = GetOverlappedResult(asynchronous, &operation, &count, TRUE);
            CHECK(!completed && GetLastError() == ERROR_HANDLE_EOF);
        } else {
            CHECK(immediate && count == stored);
            CHECK(operation.InternalHigh == stored && operation.Internal == 0);
            CHECK(WaitForSingleObject(operation.hEvent, 0) == WAIT_OBJECT_0);
            CHECK(sandloader::inflate_raw(async_payload, replacement.size()) == replacement);
        }
        CloseHandle(operation.hEvent);
        CloseHandle(asynchronous);
        std::wstring nt_path = L"\\??\\" + (root / "runtime-outer.rpf").wstring();
        UNICODE_STRING name{};
        name.Buffer = nt_path.data();
        name.Length = static_cast<USHORT>(nt_path.size() * 2);
        name.MaximumLength = name.Length + 2;
        OBJECT_ATTRIBUTES attr{};
        InitializeObjectAttributes(&attr, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
        IO_STATUS_BLOCK io{};
        HANDLE native = nullptr;
        CHECK(NtOpenFile(&native, GENERIC_READ | SYNCHRONIZE, &attr, &io, FILE_SHARE_READ,
                         FILE_SYNCHRONOUS_IO_NONALERT) == 0);
        std::uint64_t standard[3]{};
        CHECK(NtQueryInformationFile(native, &io, standard, sizeof(standard), static_cast<FILE_INFORMATION_CLASS>(5)) ==
              0);
        CHECK(standard[1] == static_cast<std::uint64_t>(virtual_size.QuadPart));
        std::array<std::uint8_t, 2048> all_information{};
        CHECK(NtQueryInformationFile(native, &io, all_information.data(), static_cast<ULONG>(all_information.size()),
                                     static_cast<FILE_INFORMATION_CLASS>(18)) == 0);
        std::uint64_t all_allocation = 0, all_eof = 0;
        memcpy(&all_allocation, all_information.data() + 40, 8);
        memcpy(&all_eof, all_information.data() + 48, 8);
        CHECK(all_allocation == standard[0] && all_eof == static_cast<std::uint64_t>(virtual_size.QuadPart));
        auto short_status =
            NtQueryInformationFile(native, &io, all_information.data(), 104, static_cast<FILE_INFORMATION_CLASS>(18));
        CHECK(short_status == static_cast<NTSTATUS>(0x80000005));
        memcpy(&all_eof, all_information.data() + 48, 8);
        CHECK(all_eof == static_cast<std::uint64_t>(physical_size.QuadPart));
        sandloader::Bytes native_toc(48);
        CHECK(ReadFile(native, native_toc.data(), 48, &count, nullptr));
        CHECK(native_toc == new_toc);
        CloseHandle(native);
        CHECK(NtCreateFile(&native, GENERIC_READ | SYNCHRONIZE, &attr, &io, nullptr, FILE_ATTRIBUTE_NORMAL,
                           FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0) == 0);
        CHECK(ReadFile(native, native_toc.data(), 48, &count, nullptr) && native_toc == new_toc);
        CloseHandle(native);
        nt_path = L"\\??\\" + conflict_path.wstring();
        name.Buffer = nt_path.data();
        name.Length = static_cast<USHORT>(nt_path.size() * 2);
        name.MaximumLength = name.Length + 2;
        CHECK(NtOpenFile(&native, GENERIC_READ | SYNCHRONIZE, &attr, &io, FILE_SHARE_READ,
                         FILE_SYNCHRONOUS_IO_NONALERT) == 0);
        CHECK(ReadFile(native, text, 8, &count, nullptr) && count == 8 && std::string(text, 8) == conflict_text);
        CloseHandle(native);
        attr.Attributes |= OBJ_INHERIT;
        auto original_attributes = attr;
        CHECK(NtCreateFile(&native, GENERIC_READ | SYNCHRONIZE, &attr, &io, nullptr, FILE_ATTRIBUTE_NORMAL,
                           FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0) == 0);
        CHECK(memcmp(&attr, &original_attributes, sizeof(attr)) == 0);
        DWORD handle_flags = 0;
        CHECK(GetHandleInformation(native, &handle_flags) && (handle_flags & HANDLE_FLAG_INHERIT));
        CHECK(ReadFile(native, text, 8, &count, nullptr) && count == 8 && std::string(text, 8) == conflict_text);
        CloseHandle(native);
        auto directory_handle = CreateFileW(root.c_str(), FILE_LIST_DIRECTORY | SYNCHRONIZE,
                                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        CHECK(directory_handle != INVALID_HANDLE_VALUE);
        std::wstring relative_path = L"runtime-outer.rpf";
        name.Buffer = relative_path.data();
        name.Length = static_cast<USHORT>(relative_path.size() * 2);
        name.MaximumLength = name.Length + 2;
        InitializeObjectAttributes(&attr, &name, OBJ_CASE_INSENSITIVE, directory_handle, nullptr);
        CHECK(NtOpenFile(&native, GENERIC_READ | SYNCHRONIZE, &attr, &io, FILE_SHARE_READ,
                         FILE_SYNCHRONOUS_IO_NONALERT) == 0);
        CHECK(ReadFile(native, native_toc.data(), 48, &count, nullptr) && native_toc == old_toc);
        CloseHandle(native);
        relative_path = L"runtime-redirect.rpf";
        name.Buffer = relative_path.data();
        name.Length = static_cast<USHORT>(relative_path.size() * 2);
        name.MaximumLength = name.Length + 2;
        CHECK(NtOpenFile(&native, GENERIC_READ | SYNCHRONIZE, &attr, &io, FILE_SHARE_READ,
                         FILE_SYNCHRONOUS_IO_NONALERT) < 0);
        CloseHandle(directory_handle);
        auto late_module = LoadLibraryW(argv[2]);
        CHECK(late_module);
        using StartupCheck = BOOL (*)();
        auto startup_check = reinterpret_cast<StartupCheck>(GetProcAddress(late_module, "StartupRedirectWorked"));
        CHECK(startup_check && startup_check());
        using ReadToc = BOOL (*)(LPCWSTR, void*);
        auto read_toc = reinterpret_cast<ReadToc>(GetProcAddress(late_module, "ReadArchiveToc"));
        CHECK(read_toc);
        sandloader::Bytes late_toc(48);
        CHECK(read_toc((root / "runtime-outer.rpf").c_str(), late_toc.data()));
        CHECK(late_toc == new_toc);
        auto outside = root.parent_path() / (root.filename().wstring() + L"-module-filter");
        for (auto [relative, selected] :
             {std::pair{L"ordinary/probe.dll", false}, std::pair{L"DSTORAGECORE.DLL-folder/probe-core.dll", true},
              std::pair{L"ordinary/prefix-dstorage.dll-suffix.dll", true}}) {
            auto path = outside / relative;
            sandloader::fs::create_directories(path.parent_path());
            sandloader::fs::copy_file(argv[2], path, sandloader::fs::copy_options::overwrite_existing);
            auto module = LoadLibraryW(path.c_str());
            CHECK(module);
            auto startup = reinterpret_cast<StartupCheck>(GetProcAddress(module, "StartupRedirectWorked"));
            auto read = reinterpret_cast<ReadToc>(GetProcAddress(module, "ReadArchiveToc"));
            CHECK(startup && read && bool(startup()) == selected);
            sandloader::Bytes module_toc(48);
            CHECK(read((root / "runtime-outer.rpf").c_str(), module_toc.data()));
            CHECK(module_toc == (selected ? new_toc : old_toc));
            // Keep distinct bases alive: the processed-base set never forgets an unloaded image.
        }
        {
            auto check_read = [&] {
                LARGE_INTEGER start{};
                CHECK(SetFilePointerEx(late, start, nullptr, FILE_BEGIN));
                sandloader::Bytes bytes(48);
                DWORD read = 0;
                SetLastError(ERROR_ACCESS_DENIED);
                CHECK(ReadFile(late, bytes.data(), 48, &read, nullptr));
                auto error = GetLastError();
                CHECK(read == 48 && bytes == new_toc);
                return error;
            };
            auto expected = check_read();
            ImportProbe failed_log(dll, "WriteFile");
            failed_log.replace(reinterpret_cast<void*>(&reject_log_write));
            CHECK(check_read() == expected);
        }
        {
            // Late reads and failures must remain observable after the startup burst.
            ImportProbe clock(dll, "GetTickCount64");
            logging_tick.store(GetTickCount64() + 60000);
            clock.replace(reinterpret_cast<void*>(&logging_clock));
            auto read_once = [&] {
                LARGE_INTEGER start{};
                CHECK(SetFilePointerEx(late, start, nullptr, FILE_BEGIN));
                sandloader::Bytes bytes(48);
                DWORD read = 0;
                CHECK(ReadFile(late, bytes.data(), 48, &read, nullptr) && read == 48 && bytes == new_toc);
            };
            auto sample_count = [&] {
                auto bytes = sandloader::read_loose(root / "SandLoader.log");
                std::string log(bytes.begin(), bytes.end());
                std::size_t count = 0, offset = 0;
                while ((offset = log.find("LOG read sampled", offset)) != std::string::npos) {
                    ++count;
                    ++offset;
                }
                return count;
            };
            for (unsigned i = 0; i < 210; ++i) read_once();
            auto samples = sample_count();
            CHECK(samples == 1);
            logging_tick.fetch_add(4999);
            read_once();
            CHECK(sample_count() == samples);
            logging_tick.fetch_add(1);
            read_once();
            CHECK(sample_count() == samples + 1);
            {
                ImportProbe failing_read(dll, "ReadFile");
                failing_read.replace(reinterpret_cast<void*>(&reject_physical_read));
                char byte = 'X';
                DWORD read = 123;
                CHECK(!ReadFile(late, &byte, 1, &read, nullptr));
                CHECK(GetLastError() == ERROR_CRC && read == 0 && byte == 'X');
            }
            auto bytes = sandloader::read_loose(root / "SandLoader.log");
            std::string log(bytes.begin(), bytes.end());
            CHECK(log.find("win32=23 reason=physical read failed") != std::string::npos);
        }
        CloseHandle(early);
        CloseHandle(late);
        for (unsigned i = 0; i < 210; ++i) {
            auto redirected = CreateFileW((root / "runtime-redirect.rpf").c_str(), GENERIC_READ, FILE_SHARE_READ,
                                          nullptr, OPEN_EXISTING, 0, nullptr);
            CHECK(redirected != INVALID_HANDLE_VALUE);
            CHECK(CloseHandle(redirected));
        }
        auto log_bytes = sandloader::read_loose(root / "SandLoader.log");
        std::string detailed_log(log_bytes.begin(), log_bytes.end());
        for (auto text : {"SESSION begin loader=SandLoader", "[pid=", " tid=", "DISCOVERY done", "CRYPTO ready",
                          "OVERRIDE relocated", "HOOK installed", "MODULE processed", "PUBLISH complete", "ROUTE whole",
                          "READ overlay", "LOG route event limit reached (200)", "] DEBUG HOOK installed",
                          "SL001 SETTINGS LoadingScreenProgress=0 Persistent=1 LooseDlc=1 ConvertLegacyAssets=1 "
                          "RebuildOpenArchives=1 Log=debug",
                          "SL100 ready: ", "SL103 DISCOVERY done"})
            CHECK(detailed_log.find(text) != std::string::npos);
        // SL000 is the first line even though the executable is hashed after attach; the pre-existing log was rotated.
        auto first_line = detailed_log.substr(0, detailed_log.find('\n'));
        CHECK(first_line.find("] INFO  SL000 SESSION begin loader=SandLoader version=0.1.0 exe=") != std::string::npos);
        CHECK(first_line.find(" exe_sha256=") != std::string::npos &&
              first_line.find(" exe_sha256=unknown") == std::string::npos);
        CHECK(first_line.find(" supported_build=no ") != std::string::npos &&
              first_line.find("[+0ms]") != std::string::npos);
        CHECK(sandloader::fs::exists(root / "SandLoader.1.log") &&
              sandloader::fs::file_size(root / "SandLoader.1.log") == 0);
        CHECK(!narrow_code_pages.empty() && std::all_of(narrow_code_pages.begin(), narrow_code_pages.end(),
                                                        [](auto page) { return page == CP_UTF8; }));
        std::cout << "ASI loading, synchronous startup routing/tracking, IAT hooks, redirects, virtual EOF/cursor, "
                     "OVERLAPPED reads, native handles, late modules and pre-hook handles passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << " (Win32 " << GetLastError() << ")\n";
        return 1;
    }
}
