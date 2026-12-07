#include "sandloader/layout.hpp"
#include "sandloader/live_cleanup.hpp"
#include <winioctl.h>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace {
namespace fs = std::filesystem;
using namespace sandloader::live_cleanup;
void write(const fs::path& path, std::size_t size) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << std::string(size, 'x');
    CHECK(out.good());
}
// Directory junctions need no privilege; MountPointReparseBuffer layout per the reparse point reference.
void make_junction(const fs::path& link, const fs::path& target) {
    fs::create_directories(link);
    std::wstring print = fs::absolute(target).native(), substitute = L"\\??\\" + print;
    auto sub_bytes = static_cast<USHORT>(substitute.size() * 2), print_bytes = static_cast<USHORT>(print.size() * 2);
    std::vector<std::uint8_t> buffer(16 + sub_bytes + 2 + print_bytes + 2);
    auto put16 = [&](std::size_t at, USHORT value) { std::memcpy(buffer.data() + at, &value, 2); };
    ULONG tag = IO_REPARSE_TAG_MOUNT_POINT;
    std::memcpy(buffer.data(), &tag, 4);
    put16(4, static_cast<USHORT>(buffer.size() - 8));
    put16(8, 0);
    put16(10, sub_bytes);
    put16(12, static_cast<USHORT>(sub_bytes + 2));
    put16(14, print_bytes);
    std::memcpy(buffer.data() + 16, substitute.data(), sub_bytes);
    std::memcpy(buffer.data() + 16 + sub_bytes + 2, print.data(), print_bytes);
    auto handle = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    CHECK(handle != INVALID_HANDLE_VALUE);
    DWORD returned = 0;
    bool ok = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, buffer.data(), static_cast<DWORD>(buffer.size()),
                              nullptr, 0, &returned, nullptr) != 0;
    CloseHandle(handle);
    CHECK(ok);
    CHECK(GetFileAttributesW(link.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT);
}
struct Child {
    PROCESS_INFORMATION info{};
    explicit Child(const fs::path& exe) {
        STARTUPINFOW startup{};
        startup.cb = sizeof startup;
        std::wstring command = L"\"" + exe.native() + L"\" --child";
        CHECK(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                             &startup, &info));
    }
    ~Child() {
        TerminateProcess(info.hProcess, 0);
        WaitForSingleObject(info.hProcess, 5000);
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
    }
};
DWORD dead_pid() {
    for (DWORD pid = 0xFFFFFFF0; pid > 0xFFFF0000; pid -= 4) {
        auto handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (handle) {
            CloseHandle(handle);
            continue;
        }
        if (GetLastError() == ERROR_INVALID_PARAMETER) return pid;
    }
    throw std::runtime_error("no free pid found");
}
std::string name(DWORD pid, ULONGLONG tick) { return std::format("{}-{}", pid, tick); }
}  // namespace
int main(int argc, char** argv) {
    if (argc > 1 && std::string_view(argv[1]) == "--child") {
        Sleep(120000);
        return 0;
    }
    try {
        std::vector<std::string> log;
        sandloader::Trace trace([&](std::string_view line) { log.emplace_back(line); });
        auto count = [&](std::string_view needle) {
            return std::count_if(log.begin(), log.end(),
                                 [&](const auto& line) { return line.find(needle) != std::string::npos; });
        };
        auto root = fs::temp_directory_path() / ("sandloader-cleanup-" + std::to_string(std::random_device{}()));
        auto live = sandloader::layout::live(root);
        fs::create_directories(live);
        CHECK(parse_session("1234-5678") && parse_session("1234-5678")->pid == 1234 &&
              parse_session("1234-5678")->tick == 5678);
        for (auto bad : {"", "1234", "1234-", "-5678", "0-5", "01234-5", "12-034", "12-34-56", "abc-1", "12-x", "+12-3",
                         " 12-3", "12-3 ", "4294967296-1", "1-18446744073709551616"})
            CHECK(!parse_session(bad));
        CHECK(GetTickCount64() > 120000);
        auto gone = dead_pid();
        CHECK(owner_state({gone, 1}) == Owner::gone && owner_state({GetCurrentProcessId(), 0}) == Owner::running);
        // Stale session with the runtime's layout: generation output plus live file blobs.
        auto stale = live / name(gone, 1);
        write(stale / "1/SandLoader/cache/rpf.cache", 1000);
        write(stale / "files/abc.bin", 24);
        write(stale / "files/def/x.rpf", 100);
        SetFileAttributesW((stale / "files/abc.bin").c_str(), FILE_ATTRIBUTE_READONLY);
        // Current process: kept whatever the tick says.
        auto current = live / name(GetCurrentProcessId(), 1);
        write(current / "files/keep.bin", 3);
        // Names outside the pattern, and a file bearing a session name, stay untouched.
        for (auto foreign : {"notes", "12-34-56", "0012-5", "12-", "abc-1"}) write(live / foreign / "f.bin", 1);
        write(live / name(gone, 2), 5);
        // Another running instance: its process predates its session tick, so it is never removed.
        auto before_child = GetTickCount64();
        auto child = std::make_unique<Child>(fs::path(argv[0]));
        auto pid = child->info.dwProcessId;
        CHECK(pid != GetCurrentProcessId());
        auto owned = live / name(pid, GetTickCount64());
        write(owned / "files/live.bin", 7);
        CHECK(owner_state(*parse_session(owned.filename().string())) == Owner::running);
        // Same PID, but the process was born a minute after this session's tick: PID reuse, removed.
        auto reused = live / name(pid, before_child - 60000);
        write(reused / "files/old.bin", 11);
        CHECK(owner_state(*parse_session(reused.filename().string())) == Owner::gone);
        // A held lock keeps a session even when process times say otherwise (e.g. after a clock change).
        auto locked = live / name(pid, before_child - 60001);
        write(locked / "files/held.bin", 2);
        auto lock = std::make_unique<SessionLock>(locked);
        CHECK(lock->held());
        // Junction inside a stale folder: the link is removed, its target is not entered.
        auto sentinel = root / "sentinel";
        write(sentinel / "precious.bin", 9);
        auto linked = live / name(gone, 5);
        write(linked / "plain.bin", 13);
        make_junction(linked / "junction", sentinel);
        CHECK(fs::exists(linked / "junction/precious.bin"));
        // A stale session name that is itself a junction: only the link goes.
        auto session_link = live / name(gone, 6);
        make_junction(session_link, sentinel);
        // An open file without delete sharing keeps its folder for a later start.
        auto busy = live / name(gone, 7);
        write(busy / "other.bin", 17);
        write(busy / "held.bin", 19);
        auto held =
            CreateFileW((busy / "held.bin").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);

        auto summary = collect(live, trace);
        CHECK(summary.removed == 4 && summary.kept == 4 && summary.failures == 1 &&
              summary.bytes == 1000 + 24 + 100 + 11 + 13 + 17);
        CHECK(!fs::exists(stale) && !fs::exists(reused) && !fs::exists(linked) && !fs::exists(session_link));
        CHECK(fs::exists(current / "files/keep.bin") && fs::exists(owned / "files/live.bin") &&
              fs::exists(locked / "files/held.bin"));
        for (auto foreign : {"notes", "12-34-56", "0012-5", "12-", "abc-1"})
            CHECK(fs::exists(live / foreign / "f.bin"));
        CHECK(fs::is_regular_file(live / name(gone, 2)));
        CHECK(fs::exists(sentinel / "precious.bin"));
        CHECK(fs::exists(busy / "held.bin") && !fs::exists(busy / "other.bin"));
        CHECK(count("SL300 CLEANUP live sessions removed=4 kept=4 failed=1 bytes_freed=") == 1);
        CHECK(count("DEBUG SL302 CLEANUP keep session=" + current.filename().string() + " reason=current_process") ==
              1);
        CHECK(count("reason=owner_running") == 1 && count("reason=locked") == 1 && count("reason=delete_failed") == 1);
        CHECK(count("DEBUG SL301 CLEANUP removed session=") == 4 && count("link=true") == 1);
        CHECK(count("WARN SL390 CLEANUP delete failed path=") == 1);
        // Releasing the lock and the open file, and ending the other instance, frees the rest.
        lock.reset();
        CloseHandle(held);
        child.reset();
        log.clear();
        summary = collect(live, trace);
        CHECK(summary.removed == 3 && summary.kept == 1 && summary.failures == 0 && summary.bytes == 2 + 7 + 19);
        CHECK(!fs::exists(locked) && !fs::exists(owned) && !fs::exists(busy));
        CHECK(fs::exists(sentinel / "precious.bin") && fs::exists(current / "files/keep.bin"));
        // Failure logging is bounded: many locked files give the limit plus one notice.
        auto noisy = live / name(gone, 8);
        std::vector<HANDLE> handles;
        for (int i = 0; i < 12; ++i) {
            write(noisy / std::format("{}.bin", i), 1);
            handles.push_back(CreateFileW((noisy / std::format("{}.bin", i)).c_str(), GENERIC_READ, FILE_SHARE_READ,
                                          nullptr, OPEN_EXISTING, 0, nullptr));
            CHECK(handles.back() != INVALID_HANDLE_VALUE);
        }
        log.clear();
        summary = collect(live, trace);
        CHECK(summary.removed == 0 && summary.failures == 1 && count("CLEANUP delete failed") == 8 &&
              count("not logged this session") == 1);
        for (auto handle : handles) CloseHandle(handle);
        // A missing root is inert; a root that is a link is not entered.
        log.clear();
        CHECK(collect(root / "missing", trace).removed == 0 &&
              count("DEBUG SL300 CLEANUP no live session directory") == 1);
        make_junction(root / "rootlink", live);
        CHECK(collect(root / "rootlink", trace).removed == 0 && fs::exists(noisy) && count("WARN SL391") == 1);
        CHECK(RemoveDirectoryW((root / "rootlink").c_str()));
        // Sessions are listed at debug only; an info-level sink sees just the summary.
        log.clear();
        collect(live, sandloader::Trace([&](std::string_view line) { log.emplace_back(line); }, false));
        CHECK(log.size() == 1 && count("SL300 CLEANUP live sessions removed=1 kept=1 failed=0") == 1 &&
              !fs::exists(noisy));
        CHECK(fs::exists(sentinel / "precious.bin"));
        fs::remove_all(root);
        std::cout << "Live session cleanup: PID reuse, locks, junctions, open files and bounded logging passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
