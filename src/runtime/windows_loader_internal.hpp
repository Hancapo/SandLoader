// Process-wide loader state and the functions shared by start-up, the file hooks and the patch worker.
#pragma once
#include <windows.h>
#include <winternl.h>
#include "sandloader/loader.hpp"
#include "sandloader/settings.hpp"
#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace windows_loader_detail {
struct RuntimeEvents {
    std::atomic<std::uint64_t> observed{0};
    std::atomic<ULONGLONG> next_sample{0};
};
struct State {
    HMODULE self = nullptr;
    sandloader::fs::path root;
    bool enhanced = false;
    std::atomic<bool> report_virtual_sizes{false};
    std::wstring module_prefix;
    sandloader::Discovery discovery;
    std::vector<sandloader::ArchivePatch> patches;
    // Generated loose DLC archives by archive path; published with the patches.
    std::unordered_map<std::string, sandloader::fs::path> loose_dlc;
    // Enhanced: whole archives rebuilt with NG tables (served instead of the mod's file) and the ones withheld because
    // they could not be rebuilt; published with the patches (BuildResult::rebuilt/withheld).
    std::unordered_map<std::string, sandloader::fs::path> rebuilt;
    std::vector<std::string> withheld;
    bool package_failed = false;
    sandloader::fs::path patched_cache;
    // patch_directory_keys(module_dir): reads inside the loader's own patch directories are never rerouted.
    std::vector<std::string> patch_keys;
    std::wstring command_w;
    std::string command_a;
    std::mutex handles_mutex, modules_mutex, ready_mutex;
    std::map<HANDLE, std::string> handles;
    std::set<HMODULE> processed;
    std::condition_variable ready_event;
    bool ready = false;
    bool initialization_failed = false;
    void* notification_cookie = nullptr;
    HANDLE log_file = INVALID_HANDLE_VALUE;
    SRWLOCK log_lock = SRWLOCK_INIT;
    // Lines are held until SL000, which needs the executable hash computed off the loader lock.
    bool log_held = true;
    std::string log_pending;
    std::atomic<bool> session_logged{false};
    sandloader::fs::path module_dir, ini, log_path;
    sandloader::settings::Settings settings;
    SYSTEMTIME started_time = [] {
        SYSTEMTIME time{};
        GetSystemTime(&time);
        return time;
    }();
    ULONGLONG started = GetTickCount64();
    sandloader::Trace trace;
    RuntimeEvents route_events, handle_events, read_events, read_bypass_events, wait_events;
    // "<event> <pack>" already reported by SL110 (once each, at info level).
    std::mutex loose_logged_mutex;
    std::set<std::string> loose_logged;
};
extern std::atomic<State*> global_state;
using NtCreate = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG,
                                  ULONG, ULONG, ULONG, PVOID, ULONG);
using NtOpen = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, ULONG, ULONG);
using NtQuery = NTSTATUS(NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, FILE_INFORMATION_CLASS);
using NtSection = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PLARGE_INTEGER, ULONG, ULONG, HANDLE);
extern NtCreate original_nt_create;
extern NtOpen original_nt_open;
extern NtQuery original_nt_query;
extern NtSection original_nt_section;

// windows_loader.cpp
sandloader::fs::path module_path(HMODULE module);
std::string narrow(std::wstring_view text, UINT code_page);
void begin_session(State& state, bool identify) noexcept;
void fail_loader(State* state, const char* message) noexcept;
LPWSTR WINAPI hook_command_w();
LPSTR WINAPI hook_command_a();
// windows_loader_hooks.cpp: the hook installed for an imported API name, or nullptr.
void* replacement(std::string_view name);
// windows_loader_worker.cpp
void patch_module(State& state, HMODULE module);
void CALLBACK loaded(ULONG reason, const void* data, void* context);
}  // namespace windows_loader_detail

DWORD WINAPI build_patches_worker(void* context);
