#include "sandloader/live_cleanup.hpp"
#include <charconv>
#include <string>
#include <vector>

namespace sandloader::live_cleanup {
namespace fs = std::filesystem;
namespace {
constexpr std::size_t failure_log_limit = 8;
constexpr unsigned max_depth = 32;
// Tolerance for converting a process creation FILETIME into the uptime clock of the session tick.
constexpr ULONGLONG tick_slack_ms = 5000;
struct Run {
    const Trace& trace;
    Summary summary;
    std::size_t failure_lines = 0;
    template <class... Args>
    void failure(std::format_string<Args...> format, Args&&... args) {
        if (failure_lines < failure_log_limit) trace(format, std::forward<Args>(args)...);
        if (++failure_lines == failure_log_limit)
            trace("WARN SL390 CLEANUP further delete failures are not logged this session");
    }
};
std::uint64_t to_u64(const FILETIME& time) { return (std::uint64_t(time.dwHighDateTime) << 32) | time.dwLowDateTime; }
struct Entry {
    std::wstring name;
    DWORD attributes;
    std::uint64_t size;
};
bool list(Run& run, const fs::path& directory, std::vector<Entry>& entries) {
    WIN32_FIND_DATAW data{};
    auto find = FindFirstFileExW((directory / L"*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr,
                                 FIND_FIRST_EX_LARGE_FETCH);
    if (find == INVALID_HANDLE_VALUE) {
        run.failure("WARN SL390 CLEANUP enumerate failed path={} win32={}", trace_path(directory), GetLastError());
        return false;
    }
    do {
        std::wstring_view name(data.cFileName);
        if (name == L"." || name == L"..") continue;
        entries.push_back(
            {std::wstring(name), data.dwFileAttributes, (std::uint64_t(data.nFileSizeHigh) << 32) | data.nFileSizeLow});
    } while (FindNextFileW(find, &data));
    auto error = GetLastError();
    FindClose(find);
    if (error == ERROR_NO_MORE_FILES) return true;
    run.failure("WARN SL390 CLEANUP enumerate interrupted path={} win32={}", trace_path(directory), error);
    return false;
}
// A reparse point is removed as a link: RemoveDirectoryW/DeleteFileW act on the link, not its target.
bool remove_link(Run& run, const fs::path& path, DWORD attributes) {
    if (attributes & FILE_ATTRIBUTE_DIRECTORY ? RemoveDirectoryW(path.c_str()) : DeleteFileW(path.c_str())) return true;
    run.failure("WARN SL390 CLEANUP link delete failed path={} win32={}", trace_path(path), GetLastError());
    return false;
}
// Deletes a real directory tree without entering reparse points; true when the directory itself is gone.
bool remove_tree(Run& run, const fs::path& directory, DWORD attributes, unsigned depth) {
    if (depth > max_depth) {
        run.failure("WARN SL390 CLEANUP delete skipped path={} reason=depth_limit", trace_path(directory));
        return false;
    }
    std::vector<Entry> entries;
    bool complete = list(run, directory, entries);
    for (const auto& entry : entries) {
        auto path = directory / entry.name;
        if (entry.attributes & FILE_ATTRIBUTE_REPARSE_POINT)
            complete = remove_link(run, path, entry.attributes) && complete;
        else if (entry.attributes & FILE_ATTRIBUTE_DIRECTORY)
            complete = remove_tree(run, path, entry.attributes, depth + 1) && complete;
        else {
            if (entry.attributes & FILE_ATTRIBUTE_READONLY)
                SetFileAttributesW(path.c_str(), entry.attributes & ~DWORD(FILE_ATTRIBUTE_READONLY));
            if (DeleteFileW(path.c_str()))
                run.summary.bytes += entry.size;
            else {
                run.failure("WARN SL390 CLEANUP delete failed path={} win32={}", trace_path(path), GetLastError());
                complete = false;
            }
        }
    }
    if (!complete) return false;
    if (attributes & FILE_ATTRIBUTE_READONLY)
        SetFileAttributesW(directory.c_str(), attributes & ~DWORD(FILE_ATTRIBUTE_READONLY));
    if (RemoveDirectoryW(directory.c_str())) return true;
    run.failure("WARN SL390 CLEANUP remove failed path={} win32={}", trace_path(directory), GetLastError());
    return false;
}
// The owner holds the lock without delete sharing, so a DELETE open fails while it lives.
bool lock_held(const fs::path& session) {
    auto lock = CreateFileW((session / lock_name).c_str(), DELETE | FILE_READ_ATTRIBUTES,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (lock == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION;
    CloseHandle(lock);
    return false;
}
}  // namespace
SessionLock::SessionLock(const fs::path& session) {
    handle_ = CreateFileW((session / lock_name).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_HIDDEN, nullptr);
}
SessionLock::~SessionLock() {
    if (held()) CloseHandle(handle_);
}
std::optional<Session> parse_session(std::string_view name) {
    auto dash = name.find('-');
    if (dash == std::string_view::npos) return std::nullopt;
    auto parse = [](std::string_view text, auto& value) {
        auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
        return !text.empty() && ec == std::errc() && end == text.data() + text.size();
    };
    Session session;
    if (!parse(name.substr(0, dash), session.pid) || !parse(name.substr(dash + 1), session.tick) || !session.pid)
        return std::nullopt;
    // Rejects leading zeros and signs, so only names this loader could have formatted match.
    if (std::format("{}-{}", session.pid, session.tick) != name) return std::nullopt;
    return session;
}
Owner owner_state(const Session& session) {
    if (session.pid == GetCurrentProcessId()) return Owner::running;
    bool waitable = true;
    auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, session.pid);
    if (!process) {
        if (GetLastError() == ERROR_INVALID_PARAMETER) return Owner::gone;
        waitable = false;
        process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, session.pid);
        if (!process) return GetLastError() == ERROR_INVALID_PARAMETER ? Owner::gone : Owner::unknown;
    }
    struct Close {
        HANDLE value;
        ~Close() { CloseHandle(value); }
    } close{process};
    DWORD code = 0;
    if (waitable ? WaitForSingleObject(process, 0) == WAIT_OBJECT_0
                 : GetExitCodeProcess(process, &code) && code != STILL_ACTIVE)
        return Owner::gone;
    FILETIME created{}, exited{}, kernel{}, user{}, now{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return Owner::unknown;
    GetSystemTimeAsFileTime(&now);
    auto uptime = GetTickCount64();
    auto age = to_u64(now) >= to_u64(created) ? (to_u64(now) - to_u64(created)) / 10000 : 0;
    // A process "older than boot" means the wall clock moved; the tick comparison is meaningless then.
    if (age > uptime) return Owner::running;
    // The owner existed before it created its session; a process born after the tick reuses the PID.
    auto born = uptime - age;
    return born > session.tick && born - session.tick > tick_slack_ms ? Owner::gone : Owner::running;
}
Summary collect(const fs::path& root, const Trace& trace) noexcept {
    Run run{trace};
    try {
        auto attributes = GetFileAttributesW(root.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            trace.debug("SL300 CLEANUP no live session directory root={}", trace_path(root));
            return run.summary;
        }
        if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            trace("WARN SL391 CLEANUP live session directory is a link; not cleaned root={}", trace_path(root));
            return run.summary;
        }
        std::vector<Entry> entries;
        list(run, root, entries);
        std::size_t seen = 0;
        for (const auto& entry : entries) {
            std::string name;
            for (auto c : entry.name) {
                if (c > 0x7f) {
                    name.clear();
                    break;
                }
                name.push_back(static_cast<char>(c));
            }
            auto session = parse_session(name);
            if (!session || !(entry.attributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            ++seen;
            auto path = root / entry.name;
            auto keep = [&](const char* reason) {
                ++run.summary.kept;
                trace.debug("SL302 CLEANUP keep session={} reason={}", name, reason);
            };
            if (session->pid == GetCurrentProcessId()) {
                keep("current_process");
                continue;
            }
            auto owner = owner_state(*session);
            if (owner == Owner::running) {
                keep("owner_running");
                continue;
            }
            if (owner == Owner::unknown) {
                keep("owner_unknown");
                continue;
            }
            bool link = (entry.attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
            if (!link && lock_held(path)) {
                keep("locked");
                continue;
            }
            auto before = run.summary.bytes;
            if (link ? remove_link(run, path, entry.attributes) : remove_tree(run, path, entry.attributes, 0)) {
                ++run.summary.removed;
                trace.debug("SL301 CLEANUP removed session={} bytes={}{}", name, run.summary.bytes - before,
                            link ? " link=true" : "");
            } else {
                ++run.summary.failures;
                keep("delete_failed");
            }
        }
        if (seen)
            trace("SL300 CLEANUP live sessions removed={} kept={} failed={} bytes_freed={} root={}",
                  run.summary.removed, run.summary.kept, run.summary.failures, run.summary.bytes, trace_path(root));
        else
            trace.debug("SL300 CLEANUP no live sessions root={}", trace_path(root));
    } catch (...) { trace("WARN SL392 CLEANUP live sessions aborted root={}", trace_path(root)); }
    return run.summary;
}
}  // namespace sandloader::live_cleanup
