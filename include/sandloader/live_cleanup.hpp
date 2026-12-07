#pragma once
#include "trace.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>

namespace sandloader::live_cleanup {
// Each live package session owns SandLoader/cache/live/<pid>-<GetTickCount64 at creation> beside SandLoader.ini
// (layout.hpp; SandLoader.live/ before the SandLoader folder, still collected at startup).
struct Session {
    DWORD pid = 0;
    ULONGLONG tick = 0;
};
// Exact <pid>-<tick> decimal name; anything else is foreign and never touched.
std::optional<Session> parse_session(std::string_view name);
inline constexpr wchar_t lock_name[] = L"session.lock";
// Held for the owning process's lifetime: an open lock proves the session is live even if process
// times are inconclusive (clock changes). Closing the handle, or process exit, releases it.
class SessionLock {
public:
    SessionLock() = default;
    explicit SessionLock(const std::filesystem::path& session);
    ~SessionLock();
    SessionLock(const SessionLock&) = delete;
    SessionLock& operator=(const SessionLock&) = delete;
    bool held() const noexcept { return handle_ != INVALID_HANDLE_VALUE; }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
};
enum class Owner { gone, running, unknown };
// gone: no such process, it exited, or it was created after the session's tick (PID reuse).
// running: the PID's process predates the tick. unknown: it cannot be queried (kept).
Owner owner_state(const Session& session);
struct Summary {
    std::size_t removed = 0, kept = 0, failures = 0;
    std::uint64_t bytes = 0;
};
// Removes sessions whose owner is gone and whose lock is not held. Keeps the current process's sessions,
// undecidable owners and anything that cannot be deleted. Reparse points are deleted as links, never followed;
// a live root that is itself a reparse point is left alone. Logs SL300-SL392.
Summary collect(const std::filesystem::path& live_root, const Trace& trace = {}) noexcept;
}  // namespace sandloader::live_cleanup
