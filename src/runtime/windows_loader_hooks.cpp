// File-API hooks: archive redirection and patch overlay for the Win32 and NT file functions, and the hook table.
#include "windows_loader_internal.hpp"
#include "sandloader/cache.hpp"
#include "sandloader/raw_io.hpp"
#include "loading_ui.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <stdexcept>

namespace windows_loader_detail {
namespace {
template <class... Args>
void limited(State& state, RuntimeEvents& counter, const char* category, std::format_string<Args...> format,
             Args&&... args) noexcept {
    sandloader::trace_detail::LastError preserve;
    auto index = counter.observed.fetch_add(1, std::memory_order_relaxed);
    // Per-event runtime lines are debug-only; the counters still feed the EXIT summary.
    if (!state.trace.debug_enabled()) return;
    if (index >= 200) {
        if (index == 200)
            state.trace.debug("LOG {} event limit reached (200); sampling at most once per 5000ms", category);
        auto now = GetTickCount64(), next = counter.next_sample.load(std::memory_order_relaxed);
        if (now < next || !counter.next_sample.compare_exchange_strong(next, now + 5000, std::memory_order_relaxed))
            return;
        state.trace.debug("LOG {} sampled event={}", category, index + 1);
    }
    state.trace.debug(format, std::forward<Args>(args)...);
}
std::string path_key(LPCWSTR path, std::size_t limit = 510) {
    if (!path) return {};
    auto bytes = narrow(path, CP_UTF8);
    return bytes.size() <= limit ? sandloader::normalize_hook_path(bytes) : "";
}
std::string path_key(LPCSTR path) { return path ? sandloader::normalize_hook_path(path) : ""; }
// SL110 once per loose DLC pack and event, unlike the capped debug ROUTE/OPEN lines: the game asked for the pack.
template <class... Args>
void loose_once(State& state, const std::string& pack, const char* event, std::format_string<Args...> format,
                Args&&... args) noexcept {
    try {
        {
            std::lock_guard lock(state.loose_logged_mutex);
            if (!state.loose_logged.insert(std::string(event) + " " + pack).second) return;
        }
        state.trace(format, std::forward<Args>(args)...);
    } catch (...) {}
}
// Loose DLC archives only exist once the worker has built them, so every lookup (open or attributes) waits.
const sandloader::fs::path* loose_redirect(State* state, const std::string& key) {
    auto pack = sandloader::loose_dlc_for(state->discovery, key);
    if (!pack) return nullptr;
    std::unique_lock lock(state->ready_mutex);
    if (!state->ready)
        limited(*state, state->wait_events, "wait", "WAIT loose_dlc requested={} worker_not_ready timeout_ms=200000",
                key);
    if (!state->ready_event.wait_for(lock, std::chrono::seconds(200), [&] { return state->ready; })) {
        state->trace("WARN loose DLC archive open timed out requested={} action=missing", key);
        return nullptr;
    }
    if (state->initialization_failed || state->package_failed) {
        limited(*state, state->route_events, "route",
                "ROUTE loose_dlc archive={} action=missing reason=composition_failed", key);
        return nullptr;
    }
    auto found = state->loose_dlc.find(pack->archive_path);
    if (found == state->loose_dlc.end()) {
        limited(*state, state->route_events, "route", "ROUTE loose_dlc archive={} action=missing reason=not_built",
                key);
        return nullptr;
    }
    limited(*state, state->route_events, "route", "ROUTE loose_dlc requested={} target={}", key,
            sandloader::trace_path(found->second));
    loose_once(*state, pack->pack, "served", "SL110 LOOSE DLC pack={} requested by the game: {} served from {}",
               pack->pack, key, sandloader::trace_path(found->second));
    return &found->second;
}
const sandloader::fs::path* whole_redirect(State* state, const std::string& key, bool opening = false) {
    if (!state || sandloader::raw_file_io()) return nullptr;
    const std::string* archive = nullptr;
    auto target = sandloader::redirect_for(state->discovery, key, false, &archive);
    if (!target) return loose_redirect(state, key);
    // Enhanced: the worker decides whether the mod's archive is served, rebuilt with NG tables or withheld (its OPEN
    // tables would crash the game), so every lookup of it, open or attributes (the size keys the tables), waits.
    const bool checked = state->enhanced && state->settings.rebuild_open_archives;
    if (checked || !state->discovery.packages.empty()) {
        std::unique_lock lock(state->ready_mutex);
        if ((opening || checked) &&
            !state->ready_event.wait_for(lock, std::chrono::seconds(200), [&] { return state->ready; })) {
            state->trace("WARN {} archive open timed out requested={} action={}", checked ? "whole" : "package", key,
                         checked ? "withheld" : "stock");
            return nullptr;
        }
        if (state->ready && (state->initialization_failed || state->package_failed)) {
            limited(*state, state->route_events, "route",
                    "ROUTE package archive={} action=stock reason=composition_failed", key);
            return nullptr;
        }
    }
    if (checked) {
        if (std::find(state->withheld.begin(), state->withheld.end(), *archive) != state->withheld.end()) {
            limited(*state, state->route_events, "route", "ROUTE whole requested={} action=withheld reason=not_rebuilt",
                    key);
            return nullptr;
        }
        if (auto found = state->rebuilt.find(*archive); found != state->rebuilt.end()) {
            limited(*state, state->route_events, "route", "ROUTE whole requested={} target={} rebuilt=true", key,
                    sandloader::trace_path(found->second));
            loose_once(*state, *archive, "rebuilt", "SL501 REBUILT archive={} requested by the game: {} served from {}",
                       *archive, key, sandloader::trace_path(found->second));
            return &found->second;
        }
    }
    limited(*state, state->route_events, "route", "ROUTE whole requested={} target={}", key,
            sandloader::trace_path(*target));
    return target;
}
const sandloader::fs::path* redirect(State* state, const std::string& key) {
    if (!state || sandloader::raw_file_io()) return nullptr;
    if (auto whole = whole_redirect(state, key, true)) return whole;
    // The game's rpf.cache, but not the generated one (or a live session's) inside SandLoader/cache.
    if (state->enhanced && key.ends_with("rpf.cache") && !sandloader::in_patch_directory(key, state->patch_keys)) {
        std::unique_lock lock(state->ready_mutex);
        if (!state->ready)
            limited(*state, state->wait_events, "wait", "WAIT cache requested={} worker_not_ready timeout_ms=200000",
                    key);
        if (!state->ready_event.wait_for(lock, std::chrono::seconds(200), [&] { return state->ready; }))
            state->trace("WARN WAIT cache timed out requested={} action=stock", key);
        else if (!state->patched_cache.empty()) {
            limited(*state, state->route_events, "route", "ROUTE cache requested={} target={}", key,
                    sandloader::trace_path(state->patched_cache));
            return &state->patched_cache;
        } else
            limited(*state, state->route_events, "route",
                    "ROUTE cache requested={} action=stock reason=no_published_cache", key);
    }
    return nullptr;
}
void track(State* state, HANDLE file, const std::string& key, bool native = false) {
    if (!state || file == INVALID_HANDLE_VALUE || !file || sandloader::raw_file_io()) return;
    if (auto archive = sandloader::watched_for(state->discovery, key)) {
        bool inserted = true;
        {
            std::lock_guard lock(state->handles_mutex);
            if (native)
                inserted = state->handles.try_emplace(file, *archive).second;
            else
                state->handles[file] = *archive;
        }
        limited(*state, state->handle_events, "handle",
                "HANDLE track handle=0x{:x} requested={} archive={} native={} updated={}",
                reinterpret_cast<std::uintptr_t>(file), key, *archive, native, inserted);
    }
}
std::string tracked(State& state, HANDLE file) {
    std::lock_guard lock(state.handles_mutex);
    auto it = state.handles.find(file);
    return it == state.handles.end() ? "" : it->second;
}
const sandloader::ArchivePatch* patch_for(State& state, const std::string& key) {
    if (key.empty() || sandloader::raw_file_io()) return nullptr;
    std::unique_lock lock(state.ready_mutex);
    if (!state.ready)
        limited(state, state.wait_events, "wait", "WAIT archive={} worker_not_ready timeout_ms=200000", key);
    if (!state.ready_event.wait_for(lock, std::chrono::seconds(200), [&] { return state.ready; })) {
        state.trace("WARN WAIT archive={} timed out action=stock", key);
        return nullptr;
    }
    // Publication is immutable and atomic; never read partially built vectors on timeout.
    for (const auto& patch : state.patches)
        if (patch.path == key) return &patch;
    limited(state, state.wait_events, "wait", "PATCH unavailable archive={} worker_ready=true action=stock", key);
    return nullptr;
}
std::uint64_t size_for(State* state, HANDLE file) {
    if (!state || !state->report_virtual_sizes.load()) return 0;
    auto patch = patch_for(*state, tracked(*state, file));
    return patch ? patch->virtual_size : 0;
}

HANDLE redirected_open(State& state, const char* api, const std::string& key, HANDLE file) {
    auto error = GetLastError();
    if (!state.discovery.packages.empty()) try {
            track(&state, file, key);
        } catch (...) {}
    limited(state, state.route_events, "route", "OPEN redirected api={} requested={} handle=0x{:x} ok={} win32={}", api,
            key, reinterpret_cast<std::uintptr_t>(file), file != INVALID_HANDLE_VALUE, error);
    try {
        if (auto pack = sandloader::loose_dlc_for(state.discovery, key))
            loose_once(state, pack->pack, file != INVALID_HANDLE_VALUE ? "opened" : "failed",
                       "SL110 LOOSE DLC pack={} opened api={} ok={} win32={}", pack->pack, api,
                       file != INVALID_HANDLE_VALUE, error);
    } catch (...) {}
    SetLastError(error);
    return file;
}
HANDLE WINAPI hook_create_w(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security, DWORD disposition,
                            DWORD flags, HANDLE template_file) {
    auto state = global_state.load();
    try {
        auto key = path_key(path);
        if (auto target = redirect(state, key))
            return redirected_open(
                *state, "CreateFileW", key,
                CreateFileW(target->c_str(), access, share, security, disposition, flags, template_file));
        auto file = CreateFileW(path, access, share, security, disposition, flags, template_file);
        auto error = GetLastError();
        try {
            track(state, file, key);
        } catch (...) {}
        SetLastError(error);
        return file;
    } catch (...) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_HANDLE_VALUE;
    }
}
HANDLE WINAPI hook_create_a(LPCSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security, DWORD disposition,
                            DWORD flags, HANDLE template_file) {
    auto state = global_state.load();
    try {
        auto key = path_key(path);
        if (auto target = redirect(state, key))
            return redirected_open(
                *state, "CreateFileA", key,
                CreateFileW(target->c_str(), access, share, security, disposition, flags, template_file));
        auto file = CreateFileA(path, access, share, security, disposition, flags, template_file);
        auto error = GetLastError();
        try {
            track(state, file, key);
        } catch (...) {}
        SetLastError(error);
        return file;
    } catch (...) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_HANDLE_VALUE;
    }
}
HANDLE WINAPI hook_create_2(LPCWSTR path, DWORD access, DWORD share, DWORD disposition,
                            LPCREATEFILE2_EXTENDED_PARAMETERS parameters) {
    auto state = global_state.load();
    try {
        auto key = path_key(path);
        if (auto target = redirect(state, key))
            return redirected_open(*state, "CreateFile2", key,
                                   CreateFile2(target->c_str(), access, share, disposition, parameters));
        auto file = CreateFile2(path, access, share, disposition, parameters);
        auto error = GetLastError();
        try {
            track(state, file, key);
        } catch (...) {}
        SetLastError(error);
        return file;
    } catch (...) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_HANDLE_VALUE;
    }
}
BOOL WINAPI hook_read(HANDLE file, LPVOID buffer, DWORD requested, LPDWORD transferred, LPOVERLAPPED overlapped) {
    if (sandloader::raw_file_io()) return ReadFile(file, buffer, requested, transferred, overlapped);
    auto state = global_state.load();
    const sandloader::ArchivePatch* patch = nullptr;
    std::uint64_t offset = 0;
    try {
        auto key = state ? tracked(*state, file) : std::string{};
        if (key.empty()) return ReadFile(file, buffer, requested, transferred, overlapped);
        bool known = true;
        if (overlapped)
            offset = (std::uint64_t(overlapped->OffsetHigh) << 32) | overlapped->Offset;
        else {
            LARGE_INTEGER zero{}, position{};
            known = SetFilePointerEx(file, zero, &position, FILE_CURRENT) && position.QuadPart >= 0;
            if (known) offset = static_cast<std::uint64_t>(position.QuadPart);
        }
        auto candidate = patch_for(*state, key);
        if (known) patch = candidate;
    } catch (...) { return ReadFile(file, buffer, requested, transferred, overlapped); }
    DWORD read = 0;
    auto count_pointer = transferred ? transferred : &read;
    auto ok = ReadFile(file, buffer, requested, count_pointer, overlapped);
    auto error = GetLastError();
    if (!patch || !buffer || (!ok && error != ERROR_HANDLE_EOF)) {
        if (state && patch)
            limited(*state, state->read_bypass_events, "read_bypass",
                    "READ bypass archive={} handle=0x{:x} offset={} requested={} ok={} win32={} reason={}", patch->path,
                    reinterpret_cast<std::uintptr_t>(file), offset, requested, bool(ok), error,
                    !buffer                     ? "null buffer"
                    : error == ERROR_IO_PENDING ? "pending completion is not patched"
                                                : "physical read failed");
        SetLastError(error);
        return ok;
    }
    try {
        auto physical = ok ? *count_pointer : 0;
        static const sandloader::Trace applied_source(
            [](std::string_view source) { sandloader::loading_ui::patch_read(source); });
        auto count = sandloader::overlay_read(*patch, offset, {static_cast<std::uint8_t*>(buffer), requested}, physical,
                                              applied_source);
        limited(*state, state->read_events, "read",
                "READ overlay archive={} handle=0x{:x} offset={} requested={} physical={} returned={} spans={} "
                "overlapped={}",
                patch->path, reinterpret_cast<std::uintptr_t>(file), offset, requested, physical, count,
                patch->spans.size(), bool(overlapped));
        if (count > physical) {
            *count_pointer = static_cast<DWORD>(count);
            if (overlapped) {
                overlapped->Internal = 0;
                overlapped->InternalHigh = count;
                if (overlapped->hEvent) SetEvent(overlapped->hEvent);
            } else {
                LARGE_INTEGER extra{};
                extra.QuadPart = static_cast<LONGLONG>(count - physical);
                SetFilePointerEx(file, extra, nullptr, FILE_CURRENT);
            }
            return TRUE;
        }
    } catch (...) {
        if (state) state->trace("ERROR READ overlay failed offset={} requested={}", offset, requested);
    }
    SetLastError(error);
    return ok;
}
BOOL WINAPI hook_close(HANDLE file) {
    try {
        if (auto state = global_state.load()) {
            std::lock_guard lock(state->handles_mutex);
            state->handles.erase(file);
        }
    } catch (...) {}
    return CloseHandle(file);
}
void WINAPI hook_exit(UINT code) {
    if (auto state = global_state.load()) begin_session(*state, false);
    if (auto state = global_state.load())
        state->trace("EXIT code={} observed_routes={} observed_handles={} observed_reads={} observed_read_bypasses={} "
                     "observed_waits={}",
                     code, state->route_events.observed.load(), state->handle_events.observed.load(),
                     state->read_events.observed.load(), state->read_bypass_events.observed.load(),
                     state->wait_events.observed.load());
    TerminateProcess(GetCurrentProcess(), code);
    ExitProcess(code);
}
BOOL WINAPI hook_size(HANDLE file, PLARGE_INTEGER size) {
    auto ok = GetFileSizeEx(file, size);
    auto error = GetLastError();
    try {
        if (ok && size)
            if (auto length = size_for(global_state.load(), file)) size->QuadPart = static_cast<LONGLONG>(length);
    } catch (...) {}
    SetLastError(error);
    return ok;
}
HANDLE WINAPI hook_mapping_w(HANDLE file, LPSECURITY_ATTRIBUTES security, DWORD protection, DWORD high, DWORD low,
                             LPCWSTR name) {
    return CreateFileMappingW(file, security, protection, high, low, name);
}
HANDLE WINAPI hook_mapping_a(HANDLE file, LPSECURITY_ATTRIBUTES security, DWORD protection, DWORD high, DWORD low,
                             LPCSTR name) {
    return CreateFileMappingA(file, security, protection, high, low, name);
}
NTSTATUS NTAPI hook_nt_section(PHANDLE section, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PLARGE_INTEGER size,
                               ULONG protection, ULONG allocation, HANDLE file) {
    return original_nt_section(section, access, attributes, size, protection, allocation, file);
}
DWORD WINAPI hook_attributes_w(LPCWSTR path) {
    try {
        if (auto target = whole_redirect(global_state.load(), path_key(path, 1022)))
            return GetFileAttributesW(target->c_str());
    } catch (...) {}
    return GetFileAttributesW(path);
}
DWORD WINAPI hook_attributes_a(LPCSTR path) {
    try {
        if (auto target = whole_redirect(global_state.load(), path_key(path)))
            return GetFileAttributesW(target->c_str());
    } catch (...) {}
    return GetFileAttributesA(path);
}
void adjust_attributes(const std::string& key, GET_FILEEX_INFO_LEVELS level, LPVOID info) {
    auto state = global_state.load();
    if (!state || !state->report_virtual_sizes.load() || !info || level != GetFileExInfoStandard) return;
    auto watched = sandloader::watched_for(state->discovery, key);
    if (!watched) return;
    if (auto patch = patch_for(*state, *watched); patch && patch->virtual_size) {
        auto data = static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(info);
        data->nFileSizeLow = static_cast<DWORD>(patch->virtual_size);
        data->nFileSizeHigh = static_cast<DWORD>(patch->virtual_size >> 32);
    }
}
BOOL WINAPI hook_attributes_ex_w(LPCWSTR path, GET_FILEEX_INFO_LEVELS level, LPVOID info) {
    try {
        if (auto target = whole_redirect(global_state.load(), path_key(path, 1022)))
            return GetFileAttributesExW(target->c_str(), level, info);
    } catch (...) {}
    auto ok = GetFileAttributesExW(path, level, info);
    auto error = GetLastError();
    try {
        if (ok) adjust_attributes(path_key(path, 1022), level, info);
    } catch (...) {}
    SetLastError(error);
    return ok;
}
BOOL WINAPI hook_attributes_ex_a(LPCSTR path, GET_FILEEX_INFO_LEVELS level, LPVOID info) {
    try {
        if (auto target = whole_redirect(global_state.load(), path_key(path)))
            return GetFileAttributesExW(target->c_str(), level, info);
    } catch (...) {}
    return GetFileAttributesExA(path, level, info);
}

std::string nt_key(POBJECT_ATTRIBUTES attr) {
    if (!attr || attr->RootDirectory || !attr->ObjectName || !attr->ObjectName->Buffer || attr->ObjectName->Length % 2)
        return {};
    if (!attr->ObjectName->Length || attr->ObjectName->Length > 2000) return {};
    auto bytes = narrow({attr->ObjectName->Buffer, attr->ObjectName->Length / sizeof(wchar_t)}, CP_UTF8);
    if (bytes.size() > 1199) return {};
    // The recovered native helpers construct a null-terminated string after conversion.
    if (auto end = bytes.find('\0'); end != std::string::npos) bytes.resize(end);
    return sandloader::normalize_hook_path(bytes);
}
struct NtRedirect {
    std::wstring path;
    UNICODE_STRING name{};
    OBJECT_ATTRIBUTES attributes{};
    bool assign(State* state, const std::string& key, POBJECT_ATTRIBUTES original) {
        auto target = whole_redirect(state, key, true);
        if (!target) return false;
        path = target->wstring();
        if (path.starts_with(L"\\\\?\\"))
            path = L"\\??\\" + path.substr(4);
        else if (path.starts_with(L"\\\\"))
            path = L"\\??\\UNC\\" + path.substr(2);
        else
            path = L"\\??\\" + path;
        if (path.size() > 32766) throw std::runtime_error("NT redirect path too long");
        name.Length = static_cast<USHORT>(path.size() * 2);
        name.MaximumLength = name.Length + 2;
        name.Buffer = path.data();
        attributes = *original;
        attributes.RootDirectory = nullptr;
        attributes.ObjectName = &name;
        return true;
    }
};
NTSTATUS NTAPI hook_nt_create(PHANDLE file, ACCESS_MASK access, POBJECT_ATTRIBUTES attr, PIO_STATUS_BLOCK io,
                              PLARGE_INTEGER allocation, ULONG flags, ULONG share, ULONG disposition, ULONG options,
                              PVOID ea, ULONG ea_length) {
    try {
        auto state = global_state.load();
        auto key = nt_key(attr);
        NtRedirect redirection;
        if (redirection.assign(state, key, attr)) {
            auto status = original_nt_create(file, access, &redirection.attributes, io, allocation, flags, share,
                                             disposition, options, ea, ea_length);
            if (!state->discovery.packages.empty()) try {
                    if (status == 0 && file) track(state, *file, key, true);
                } catch (...) {}
            limited(*state, state->route_events, "route",
                    "OPEN redirected api=NtCreateFile requested={} status=0x{:08x}", key, static_cast<ULONG>(status));
            try {
                if (auto pack = sandloader::loose_dlc_for(state->discovery, key))
                    loose_once(*state, pack->pack, status == 0 ? "opened" : "failed",
                               "SL110 LOOSE DLC pack={} opened api=NtCreateFile status=0x{:08x}", pack->pack,
                               static_cast<ULONG>(status));
            } catch (...) {}
            return status;
        }
        auto status =
            original_nt_create(file, access, attr, io, allocation, flags, share, disposition, options, ea, ea_length);
        try {
            if (status == 0 && file) track(state, *file, key, true);
        } catch (...) {}
        return status;
    } catch (...) { return static_cast<NTSTATUS>(0xc0000017); }
}
NTSTATUS NTAPI hook_nt_open(PHANDLE file, ACCESS_MASK access, POBJECT_ATTRIBUTES attr, PIO_STATUS_BLOCK io, ULONG share,
                            ULONG options) {
    try {
        auto state = global_state.load();
        auto key = nt_key(attr);
        NtRedirect redirection;
        if (redirection.assign(state, key, attr)) {
            auto status = original_nt_open(file, access, &redirection.attributes, io, share, options);
            if (!state->discovery.packages.empty()) try {
                    if (status == 0 && file) track(state, *file, key, true);
                } catch (...) {}
            limited(*state, state->route_events, "route", "OPEN redirected api=NtOpenFile requested={} status=0x{:08x}",
                    key, static_cast<ULONG>(status));
            return status;
        }
        auto status = original_nt_open(file, access, attr, io, share, options);
        try {
            if (status == 0 && file) track(state, *file, key, true);
        } catch (...) {}
        return status;
    } catch (...) { return static_cast<NTSTATUS>(0xc0000017); }
}
NTSTATUS NTAPI hook_nt_query(HANDLE file, PIO_STATUS_BLOCK io, PVOID information, ULONG length,
                             FILE_INFORMATION_CLASS kind) {
    auto status = original_nt_query(file, io, information, length, kind);
    try {
        if (status == 0 && information && ((kind == 5 && length >= 24) || (kind == 18 && length >= 56))) {
            if (auto size = size_for(global_state.load(), file))
                memcpy(static_cast<std::uint8_t*>(information) + (kind == 5 ? 8 : 48), &size, 8);
        }
    } catch (...) {}
    return status;
}
}  // namespace

void* replacement(std::string_view name) {
#define HOOK(api, function)                                                                                            \
    if (name == api) return reinterpret_cast<void*>(&function)
    HOOK("CreateFileW", hook_create_w);
    HOOK("CreateFileA", hook_create_a);
    HOOK("CreateFile2", hook_create_2);
    HOOK("ReadFile", hook_read);
    HOOK("CloseHandle", hook_close);
    HOOK("GetFileSizeEx", hook_size);
    HOOK("ExitProcess", hook_exit);
    HOOK("GetFileAttributesW", hook_attributes_w);
    HOOK("GetFileAttributesA", hook_attributes_a);
    HOOK("GetFileAttributesExW", hook_attributes_ex_w);
    HOOK("GetFileAttributesExA", hook_attributes_ex_a);
    HOOK("CreateFileMappingW", hook_mapping_w);
    HOOK("CreateFileMappingA", hook_mapping_a);
    if (original_nt_create) { HOOK("NtCreateFile", hook_nt_create); }
    if (original_nt_open) { HOOK("NtOpenFile", hook_nt_open); }
    if (original_nt_query) { HOOK("NtQueryInformationFile", hook_nt_query); }
    if (original_nt_section) {
        HOOK("NtCreateSection", hook_nt_section);
        HOOK("ZwCreateSection", hook_nt_section);
    }
    if (auto state = global_state.load(); state && !state->command_w.empty()) {
        HOOK("GetCommandLineW", hook_command_w);
        HOOK("GetCommandLineA", hook_command_a);
    }
#undef HOOK
    return nullptr;
}
}  // namespace windows_loader_detail
