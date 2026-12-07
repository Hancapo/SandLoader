// Loader start-up: settings, session log, discovery report, the -forcewin32 command line and hook installation.
#include "windows_loader_internal.hpp"
#include "sandloader/cache.hpp"
#include "sandloader/layout.hpp"
#include "core/native_ui.hpp"
#include <algorithm>
#include <cwctype>
#include <format>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace windows_loader_detail {
std::atomic<State*> global_state{nullptr};
NtCreate original_nt_create = nullptr;
NtOpen original_nt_open = nullptr;
NtQuery original_nt_query = nullptr;
NtSection original_nt_section = nullptr;

namespace {
// "[UTC] [+ms] [pid tid] LEVEL text": a leading DEBUG/WARN/ERROR word in the message becomes the level column.
std::string format_line(State& state, std::string_view message, const SYSTEMTIME& time, ULONGLONG tick) {
    std::string_view level = "INFO";
    for (std::string_view name : {"DEBUG", "WARN", "ERROR"})
        if (message.size() > name.size() && message.starts_with(name) && message[name.size()] == ' ') {
            level = name;
            message.remove_prefix(name.size() + 1);
            break;
        }
    std::string clean(message);
    for (auto& c : clean)
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
    return std::format("[{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z] [+{}ms] [pid={} tid={}] {:<5} {}\r\n", time.wYear,
                       time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, time.wMilliseconds,
                       tick - state.started, GetCurrentProcessId(), GetCurrentThreadId(), level, clean);
}
void write_file_locked(State& state, std::string_view data) {
    DWORD written = 0;
    auto ok = WriteFile(state.log_file, data.data(), static_cast<DWORD>(data.size()), &written, nullptr);
    if (!ok || written != data.size()) OutputDebugStringA("SandLoader: log write failed or was incomplete\n");
}
void write_log(State& state, std::string_view message) {
    SYSTEMTIME time{};
    GetSystemTime(&time);
    auto line = format_line(state, message, time, GetTickCount64());
    OutputDebugStringA(line.c_str());
    if (state.log_file == INVALID_HANDLE_VALUE) return;
    AcquireSRWLockExclusive(&state.log_lock);
    if (!state.log_held)
        write_file_locked(state, line);
    else if (state.log_pending.size() < (16u << 20))
        state.log_pending += line;
    ReleaseSRWLockExclusive(&state.log_lock);
}
}  // namespace
// Writes SL000 stamped at session start, then every held line. identify=false is for failure/exit paths that
// must not wait for (or, under the loader lock, start) hashing the executable.
void begin_session(State& state, bool identify) noexcept {
    if (state.session_logged.exchange(true)) return;
    try {
        auto executable = module_path(nullptr);
        sandloader::native_ui::ExecutableIdentity identity;
        if (identify) identity = sandloader::native_ui::executable_identity(executable);
        auto hash = identity.sha256.empty() ? std::string("unknown") : identity.sha256.substr(0, 12);
        auto message =
            std::format("SL000 SESSION begin loader=SandLoader version={} exe={} exe_version={} exe_sha256={} "
                        "supported_build={} module={} log={}",
                        SANDLOADER_VERSION, sandloader::trace_path(executable),
                        identity.version.empty() ? "unknown" : identity.version, hash,
                        !identify            ? "unknown"
                        : identity.supported ? "yes"
                                             : "no",
                        sandloader::trace_path(module_path(state.self)), sandloader::trace_path(state.log_path));
        auto line = format_line(state, message, state.started_time, state.started);
        OutputDebugStringA(line.c_str());
        if (state.log_file != INVALID_HANDLE_VALUE) {
            AcquireSRWLockExclusive(&state.log_lock);
            line += state.log_pending;
            state.log_pending.clear();
            state.log_pending.shrink_to_fit();
            state.log_held = false;
            write_file_locked(state, line);
            ReleaseSRWLockExclusive(&state.log_lock);
        }
        if (!identity.error.empty())
            state.trace("WARN SL093 executable identity unavailable: {}", identity.error);
        else if (identify && !identity.supported &&
                 sandloader::lower_ascii(sandloader::trace_path(executable.filename())) == "gta5_enhanced.exe")
            state.trace("WARN SL092 GTA5_Enhanced.exe is not the supported build {} (sha256 {}); native menu, loading "
                        "text and live toggles stay off",
                        sandloader::native_ui::supported_version, hash);
    } catch (...) {
        AcquireSRWLockExclusive(&state.log_lock);
        if (state.log_file != INVALID_HANDLE_VALUE) write_file_locked(state, state.log_pending);
        state.log_pending.clear();
        state.log_held = false;
        ReleaseSRWLockExclusive(&state.log_lock);
    }
}
sandloader::fs::path module_path(HMODULE module) {
    wchar_t path[32768]{};
    auto length = GetModuleFileNameW(module, path, 32768);
    if (!length || length == 32768) throw std::runtime_error("cannot obtain module path");
    return sandloader::fs::path(path);
}
std::string narrow(std::wstring_view text, UINT code_page) {
    if (text.empty()) return {};
    int count =
        WideCharToMultiByte(code_page, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (!count) return {};
    std::string out(count, 0);
    WideCharToMultiByte(code_page, 0, text.data(), static_cast<int>(text.size()), out.data(), count, nullptr, nullptr);
    return out;
}

LPWSTR WINAPI hook_command_w() {
    auto state = global_state.load();
    return state && !state->command_w.empty() ? state->command_w.data() : GetCommandLineW();
}
LPSTR WINAPI hook_command_a() {
    auto state = global_state.load();
    return state && !state->command_a.empty() ? state->command_a.data() : GetCommandLineA();
}
namespace {
void prepare_command_line(State& state) {
    auto active = !state.discovery.watched.empty() || !state.discovery.redirects.empty() ||
                  std::any_of(state.discovery.loose_dlc.begin(), state.discovery.loose_dlc.end(),
                              [](const auto& pack) { return pack.skipped.empty(); });
    if (!state.enhanced || !active) {
        state.trace("COMMANDLINE forcewin32 not needed enhanced={} active_mods={}", state.enhanced, active);
        return;
    }
    std::wstring command = GetCommandLineW();
    if (command.find(L"-forcewin32") != std::wstring::npos) {
        state.trace("COMMANDLINE forcewin32 already present");
        return;
    }
    command += L" -forcewin32";
    if (command.size() > 32766) throw std::runtime_error("Enhanced command line exceeds UNICODE_STRING capacity");
    state.command_w = std::move(command);
    state.command_a = narrow(state.command_w, CP_ACP);
    auto& current = NtCurrentTeb()->ProcessEnvironmentBlock->ProcessParameters->CommandLine;
    current.Buffer = state.command_w.data();
    current.Length = static_cast<USHORT>(state.command_w.size() * 2);
    current.MaximumLength = current.Length + 2;
    state.trace("COMMANDLINE forcewin32 added to PEB and getter buffers");
    auto path = state.root / "commandline.txt";
    std::ifstream input(path, std::ios::binary);
    std::string existing;
    if (input)
        existing.assign(std::istreambuf_iterator<char>(input), {});
    else if (sandloader::fs::exists(path))
        throw std::runtime_error("cannot read existing commandline.txt");
    if (input.bad()) throw std::runtime_error("cannot read commandline.txt completely");
    input.close();
    if (existing.find("-forcewin32") != std::string::npos) {
        state.trace("COMMANDLINE commandline.txt already contains forcewin32");
        return;
    }
    std::ofstream output(path, std::ios::binary | std::ios::app);
    if (!existing.empty() && existing.back() != '\n' && existing.back() != ' ') output << "\r\n";
    output << "-forcewin32\r\n";
    output.close();
    if (!output) throw std::runtime_error("cannot append -forcewin32 to commandline.txt");
    state.trace("COMMANDLINE appended forcewin32 file={}", sandloader::trace_path(path));
}
}  // namespace
void fail_loader(State* state, const char* message) noexcept {
    if (!state) return;
    try {
        {
            std::lock_guard lock(state->ready_mutex);
            state->initialization_failed = true;
            state->ready = true;
        }
        state->ready_event.notify_all();
        state->trace("ERROR SL190 initialization failed: {}", message);
        begin_session(*state, false);
    } catch (...) {}
}
}  // namespace windows_loader_detail

using namespace windows_loader_detail;

void initialize_loader(HMODULE module) noexcept {
    State* state = nullptr;
    try {
        // Process-lifetime state: imports and loader callbacks keep referencing these objects.
        state = new State;
        state->self = module;
        auto executable = module_path(nullptr);
        state->root = executable.parent_path();
        // Settings and log live beside the ASI, the generated cache and live sessions in SandLoader/cache beside it
        // (layout.hpp); mods are in the game folder's SandLoader/mods.
        state->module_dir = module_path(module).parent_path();
        state->ini = state->module_dir / "SandLoader.ini";
        state->patch_keys = sandloader::patch_directory_keys(state->module_dir);
        auto config = sandloader::settings::load(state->ini);
        state->settings = config.values;
        // One previous session is kept: SandLoader.log becomes SandLoader.1.log, replacing the older one.
        state->log_path = state->module_dir / "SandLoader.log";
        auto previous_log = state->module_dir / "SandLoader.1.log";
        auto rotate_error = MoveFileExW(state->log_path.c_str(), previous_log.c_str(), MOVEFILE_REPLACE_EXISTING)
                                ? ERROR_SUCCESS
                                : GetLastError();
        state->log_file = CreateFileW(state->log_path.c_str(), FILE_APPEND_DATA,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
        auto log_error = GetLastError();
        state->trace = sandloader::Trace([state](std::string_view message) { write_log(*state, message); },
                                         state->settings.log_level == sandloader::settings::LogLevel::debug);
        if (state->log_file == INVALID_HANDLE_VALUE)
            state->trace("ERROR SL094 log file unavailable win32={} using OutputDebugString only", log_error);
        else if (rotate_error != ERROR_SUCCESS && rotate_error != ERROR_FILE_NOT_FOUND)
            state->trace("WARN SL095 previous log could not be moved to SandLoader.1.log win32={}; appending",
                         rotate_error);
        state->trace("SL001 SETTINGS {} ini={}", sandloader::settings::describe(state->settings),
                     sandloader::trace_path(state->ini));
        if (config.created)
            state->trace("SL002 SETTINGS default SandLoader.ini created path={}", sandloader::trace_path(state->ini));
        for (const auto& warning : config.warnings) state->trace("WARN {}", warning);
        state->trace("SESSION asset_conversion={} handling_merge=excluded runtime_initial_events=200_per_category "
                     "runtime_sample_interval_ms=5000",
                     state->settings.convert_legacy_assets ? "legacy_to_enhanced_when_bridge_present" : "off");
        state->enhanced = sandloader::detect_enhanced(state->root, executable.filename().string());
        state->trace("STARTUP mode={} root={}", state->enhanced ? "Enhanced" : "Legacy",
                     sandloader::trace_path(state->root));
        state->report_virtual_sizes.store(!state->enhanced);
        state->module_prefix = state->root.wstring() + L"\\";
        std::transform(state->module_prefix.begin(), state->module_prefix.end(), state->module_prefix.begin(),
                       [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
        auto mods_root = sandloader::layout::mods(state->root);
        state->trace.debug("DISCOVERY begin directory={}", sandloader::trace_path(mods_root));
        state->discovery = sandloader::discover(mods_root, state->ini);
        if (auto old = sandloader::layout::stranded_mods(state->root))
            state->trace("WARN SL199 MODS {}", sandloader::layout::stranded_mods_message(*old));
        for (const auto& package : state->discovery.packages) {
            state->trace(
                "SL101 MOD folder={} name={} version={} author={} enabled={} valid={} priority={} image={} types={}",
                package.id, package.name, package.version, package.author, package.enabled, package.valid,
                package.priority, sandloader::trace_path(package.image), package.types.size());
            // Not rewritten here; a Mods tab save of Enabled removes it from that section.
            if (sandloader::settings::has_key(state->ini, (L"Mod:" + package.root.filename().wstring()).c_str(),
                                              sandloader::settings::obsolete_mod_key))
                state->trace("SL108 MOD {} VisualSettingsEnabled is no longer used; ignored", package.id);
        }
        for (const auto& p : state->discovery.live_interiors)
            state->trace("SL411 LIVE INTERIOR mod={} pack={} maps={} proxies={} live={} reason={}", p.mod_id, p.pack,
                         p.maps.size(), p.proxies(), p.refusal.empty(),
                         p.refusal.empty() ? std::string("mounted whether enabled or not") : p.refusal);
        for (const auto& p : state->discovery.live_change_sets) {
            std::string sets;
            for (const auto& set : p.sets) sets += (sets.empty() ? "" : ",") + set.name;
            state->trace(
                "SL421 LIVE CHANGESET mod={} pack={} name_hash={:#010x} sets={} maps={} proxies={} live={} reason={}",
                p.mod_id, p.pack, p.name_hash, sets.empty() ? "-" : sets, p.maps.size(), p.proxies(), p.refusal.empty(),
                p.refusal.empty() ? std::string("mounted whether enabled or not") : p.refusal);
        }
        for (const auto& conflict : state->discovery.conflicts) state->trace("SL102 CONFLICT {}", conflict);
        for (std::size_t i = 0; i < state->discovery.overrides.size(); ++i) {
            const auto& mod = state->discovery.overrides[i];
            state->trace.debug(
                "DISCOVERY record={} mod={} priority={} relative={} source={} archive={} inner={} route={}", i,
                mod.mod_id.empty() ? "Loose files" : mod.mod_id, mod.priority, mod.relative_path,
                sandloader::trace_path(mod.disk_path), mod.archive_path, mod.inner_path,
                mod.archive_path.empty() ? "ignored by archive loader"
                : mod.inner_path.empty() ? "whole archive redirect"
                                         : "inner override");
        }
        for (const auto& [suffix, target] : state->discovery.redirects)
            state->trace.debug("DISCOVERY redirect_match_order suffix={} target={}", suffix,
                               sandloader::trace_path(target));
        for (const auto& archive : state->discovery.watched) state->trace.debug("DISCOVERY watch={}", archive);
        for (const auto& pack : state->discovery.dlc_packs) state->trace.debug("DISCOVERY dlc={}", pack);
        for (const auto& error : state->discovery.diagnostics) state->trace("WARN SL192 DISCOVERY {}", error);
        for (const auto& pack : state->discovery.loose_dlc) {
            std::set<std::string> owners;
            for (const auto& file : pack.files) owners.insert(file.mod_id.empty() ? "Loose files" : file.mod_id);
            std::string mods;
            for (const auto& owner : owners) mods += (mods.empty() ? "" : ",") + owner;
            state->trace("SL104 LOOSE DLC pack={} archive={} files={} mods={}", pack.pack, pack.archive_path,
                         pack.files.size(), mods);
            for (const auto& warning : pack.warnings)
                state->trace("WARN SL194 LOOSE DLC pack={} {}", pack.pack, warning);
            if (!pack.skipped.empty())
                state->trace("WARN SL195 LOOSE DLC pack={} archive={} skipped: {}", pack.pack, pack.archive_path,
                             pack.skipped);
        }
        state->trace("SL103 DISCOVERY done records={} redirects={} watched={} dlc_packs={} suppress_dlclist={} "
                     "suppress_gameconfig={}",
                     state->discovery.overrides.size(), state->discovery.redirects.size(),
                     state->discovery.watched.size(), state->discovery.dlc_packs.size(),
                     state->discovery.suppress_dlclist, state->discovery.suppress_gameconfig);
        try {
            prepare_command_line(*state);
        } catch (const std::exception& e) { state->trace("WARN COMMANDLINE {}", e.what()); }
        auto ntdll = GetModuleHandleW(L"ntdll.dll");
        original_nt_create = reinterpret_cast<NtCreate>(GetProcAddress(ntdll, "NtCreateFile"));
        original_nt_open = reinterpret_cast<NtOpen>(GetProcAddress(ntdll, "NtOpenFile"));
        original_nt_query = reinterpret_cast<NtQuery>(GetProcAddress(ntdll, "NtQueryInformationFile"));
        original_nt_section = reinterpret_cast<NtSection>(GetProcAddress(ntdll, "NtCreateSection"));
        global_state.store(state);
        using Register = NTSTATUS(NTAPI*)(ULONG, decltype(&loaded), PVOID, PVOID*);
        auto register_notification = reinterpret_cast<Register>(GetProcAddress(ntdll, "LdrRegisterDllNotification"));
        if (register_notification) {
            auto status = register_notification(0, loaded, state, &state->notification_cookie);
            state->trace.debug("MODULE notification registration status=0x{:08x}", static_cast<ULONG>(status));
        } else
            state->trace("WARN MODULE notifications unavailable; polling only");
        patch_module(*state, GetModuleHandleW(nullptr));
        auto thread = CreateThread(nullptr, 0, build_patches_worker, state, 0, nullptr);
        if (!thread) throw std::runtime_error("patch worker thread could not start");
        CloseHandle(thread);
        state->trace("STARTUP attach complete worker_created=true");
    } catch (const std::exception& e) { fail_loader(state, e.what()); } catch (...) {
        fail_loader(state, "unknown attach failure");
    }
}
