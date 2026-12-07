// Import-table patching of loaded modules and the worker thread that builds and publishes the archive patches.
#include "windows_loader_internal.hpp"
#include <tlhelp32.h>
#include "sandloader/build_cache.hpp"
#include "sandloader/layout.hpp"
#include "sandloader/live_cleanup.hpp"
#include "sandloader/raw_io.hpp"
#include "loading_ui.hpp"
#include "mods_ui.hpp"
#include "live_visual.hpp"
#include "game/native_interiors.hpp"
#include "game/native_change_sets.hpp"
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <cwctype>

namespace windows_loader_detail {
namespace {
bool selected(State& state, HMODULE module) {
    if (module == GetModuleHandleW(nullptr)) return true;
    wchar_t buffer[MAX_PATH]{};
    auto length = GetModuleFileNameW(module, buffer, MAX_PATH);
    std::wstring path(buffer, length);
    std::transform(path.begin(), path.end(), path.begin(), [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
    return path.find(L"dstoragecore.dll") != std::wstring::npos || path.find(L"dstorage.dll") != std::wstring::npos ||
           (!state.module_prefix.empty() && path.starts_with(state.module_prefix));
}
}  // namespace

void patch_module(State& state, HMODULE module) {
    if (!module || module == state.self) return;
    {
        std::lock_guard lock(state.modules_mutex);
        if (state.processed.contains(module)) return;
    }
    auto base = reinterpret_cast<std::uint8_t*>(module);
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 0x100000) return;
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return;
    const auto size = nt->OptionalHeader.SizeOfImage;
    unsigned installed = 0, failed = 0;
    auto within = [&](std::uint64_t offset, std::uint64_t count) { return offset <= size && count <= size - offset; };
    auto directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (directory.VirtualAddress && directory.Size && within(directory.VirtualAddress, directory.Size)) {
        for (std::size_t d = directory.VirtualAddress;
             within(d, sizeof(IMAGE_IMPORT_DESCRIPTOR)) &&
             d + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= std::uint64_t(directory.VirtualAddress) + directory.Size;
             d += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
            auto descriptor = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + d);
            if (!descriptor->Name) break;
            if (!descriptor->OriginalFirstThunk || !descriptor->FirstThunk) continue;
            for (std::uint64_t i = 0;; i += sizeof(IMAGE_THUNK_DATA64)) {
                auto lookup_rva = descriptor->OriginalFirstThunk + i, slot_rva = descriptor->FirstThunk + i;
                if (!within(lookup_rva, 8) || !within(slot_rva, 8)) break;
                auto lookup = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + lookup_rva);
                auto slot = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + slot_rva);
                if (!lookup->u1.AddressOfData || !slot->u1.Function) break;
                if (IMAGE_SNAP_BY_ORDINAL64(lookup->u1.Ordinal) || !within(lookup->u1.AddressOfData, 3)) continue;
                auto name = reinterpret_cast<const char*>(base + lookup->u1.AddressOfData + 2);
                auto end = static_cast<const char*>(memchr(name, 0, size - lookup->u1.AddressOfData - 2));
                if (!end) continue;
                auto hook = replacement({name, static_cast<std::size_t>(end - name)});
                if (!hook || slot->u1.Function == reinterpret_cast<ULONGLONG>(hook)) continue;
                DWORD old = 0, ignored = 0;
                if (!VirtualProtect(&slot->u1.Function, 8, PAGE_EXECUTE_READWRITE, &old)) {
                    ++failed;
                    state.trace("WARN HOOK module=0x{:x} api={} VirtualProtect failed win32={}",
                                reinterpret_cast<std::uintptr_t>(module), name, GetLastError());
                    continue;
                }
                InterlockedExchangePointer(reinterpret_cast<void* volatile*>(&slot->u1.Function), hook);
                FlushInstructionCache(GetCurrentProcess(), &slot->u1.Function, 8);
                if (!VirtualProtect(&slot->u1.Function, 8, old, &ignored))
                    state.trace("WARN HOOK module=0x{:x} api={} protection restore failed win32={}",
                                reinterpret_cast<std::uintptr_t>(module), name, GetLastError());
                ++installed;
                state.trace.debug("HOOK installed module=0x{:x} api={}", reinterpret_cast<std::uintptr_t>(module),
                                  name);
            }
        }
    }
    {
        std::lock_guard lock(state.modules_mutex);
        state.processed.insert(module);
    }
    state.trace.debug("MODULE processed path={} base=0x{:x} installed={} failed={}",
                      sandloader::trace_path(module_path(module)), reinterpret_cast<std::uintptr_t>(module), installed,
                      failed);
}

namespace {
void patch_modules(State& state) {
    patch_module(state, GetModuleHandleW(nullptr));
    auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
    if (snapshot == INVALID_HANDLE_VALUE) return;
    struct Close {
        HANDLE h;
        ~Close() { CloseHandle(h); }
    } close{snapshot};
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Module32FirstW(snapshot, &entry)) return;
    do {
        HMODULE held = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(entry.modBaseAddr),
                                &held))
            continue;
        try {
            if (selected(state, held)) patch_module(state, held);
        } catch (...) {}
        FreeLibrary(held);
    } while (Module32NextW(snapshot, &entry));
}
struct LoadedModule {
    ULONG flags;
    const UNICODE_STRING* full_name;
    const UNICODE_STRING* base_name;
    HMODULE module;
    ULONG image_size;
};
static_assert(offsetof(LoadedModule, module) == 24);
}  // namespace
void CALLBACK loaded(ULONG reason, const void* data, void* context) {
    if (reason != 1 || !data || !context) return;
    auto module = static_cast<const LoadedModule*>(data)->module;
    auto& state = *static_cast<State*>(context);
    try {
        if (module && selected(state, module)) patch_module(state, module);
    } catch (...) {}
}
namespace {
DWORD WINAPI poll_modules(void* context) {
    auto& state = *static_cast<State*>(context);
    state.trace.debug("MODULE poller begin passes=120 interval_ms=500");
    for (unsigned polls = 0; polls < 120; ++polls) {
        try {
            patch_modules(state);
        } catch (...) {}
        Sleep(500);
    }
    state.trace.debug("MODULE poller finished passes=120");
    return 0;
}
}  // namespace
}  // namespace windows_loader_detail

using namespace windows_loader_detail;

DWORD WINAPI build_patches_worker(void* context) {
    auto state = static_cast<State*>(context);
    sandloader::RawFileScope raw_io;
    try {
        begin_session(*state, true);
        state->trace.debug("WORKER begin");
        if (state->enhanced) {
            sandloader::mods_ui::start(module_path(nullptr), state->discovery.packages, state->trace,
                                       {sandloader::live_visual::status, sandloader::live_visual::request,
                                        sandloader::live_visual::toggle_state});
            sandloader::loading_ui::start(module_path(nullptr), state->settings.loading_screen_progress, state->trace);
        }
        patch_modules(*state);
        auto poller = CreateThread(nullptr, 0, poll_modules, state, 0, nullptr);
        if (poller)
            CloseHandle(poller);
        else
            state->trace("WARN MODULE polling thread could not start win32={}", GetLastError());
        sandloader::BuildCacheOptions cache_options;
        cache_options.enabled = state->settings.cache_persistent;
        // The conversion bridge is loaded from SandLoader/ beside the ASI, lazily, on this worker (convert.hpp).
        cache_options.convert = {state->settings.convert_legacy_assets,
                                 sandloader::layout::converter(state->module_dir)};
        // [Loader] RebuildOpenArchives=0: whole archives are served as they are (BuildCacheOptions::rebuild_wanted).
        if (!state->settings.rebuild_open_archives)
            cache_options.rebuild_wanted = [](const sandloader::Override&, std::string_view) { return false; };
        // Before any patch is built: only an armed level-init hook may serve interior maps hidden (README "Live interior switching").
        if (state->enhanced)
            cache_options.live_interiors =
                sandloader::native_interiors::arm(module_path(nullptr), state->discovery, state->trace);
        // Likewise for DLC map change-set packs: only armed hooks keep a mounted disabled pack off (README "Live DLC map switching").
        if (state->enhanced)
            cache_options.live_change_sets =
                sandloader::native_change_sets::arm(module_path(nullptr), state->discovery, state->trace);
        auto result = sandloader::build_patches(
            state->root, state->discovery, state->module_dir, state->enhanced, state->trace,
            sandloader::Trace([](std::string_view message) { sandloader::loading_ui::update(message); }),
            &cache_options);
        for (const auto& message : result.diagnostics) state->trace("WARN SL193 BUILD {}", message);
        if (!result.failed_archives.empty())
            state->trace("ERROR SL191 PACKAGE composition rejected archives={} action=stock_for_all_package_archives",
                         result.failed_archives.size());
        auto count = result.patches.size();
        if (state->enhanced && result.failed_archives.empty())
            sandloader::live_visual::prepare(module_path(nullptr), state->root, state->ini, state->discovery, result,
                                             state->trace, sandloader::mods_ui::refresh_status);
        // Arm file recording before publishing patches and releasing waiting readers.
        sandloader::loading_ui::finish();
        {
            std::lock_guard lock(state->ready_mutex);
            state->patches = std::move(result.patches);
            state->patched_cache = std::move(result.patched_cache);
            state->loose_dlc = std::move(result.loose_dlc);
            state->rebuilt = std::move(result.rebuilt);
            state->withheld = std::move(result.withheld);
            state->package_failed = !result.failed_archives.empty();
            state->report_virtual_sizes.store(std::any_of(state->patches.begin(), state->patches.end(),
                                                          [](const auto& patch) { return patch.virtual_size != 0; }));
            state->ready = true;
        }
        state->ready_event.notify_all();
        state->trace("PUBLISH complete archives={} virtual_sizes={} cache={} diagnostics={}", count,
                     state->report_virtual_sizes.load(),
                     state->patched_cache.empty() ? "none" : sandloader::trace_path(state->patched_cache),
                     result.diagnostics.size());
        auto enabled = std::count_if(state->discovery.packages.begin(), state->discovery.packages.end(),
                                     [](const auto& package) { return package.valid && package.enabled; });
        state->trace("SL100 ready: {} archive patch records mods={} enabled={} records={} diagnostics={} loose_dlc={} "
                     "elapsed_ms={}",
                     count, state->discovery.packages.size(), enabled, state->discovery.overrides.size(),
                     result.diagnostics.size(), state->loose_dlc.size(), GetTickCount64() - state->started);
        // After publication, so stale-session deletion never delays the game's first archive reads. Sessions from releases
        // before the SandLoader folder are in SandLoader.live; that folder goes once it is empty.
        sandloader::live_cleanup::collect(sandloader::layout::live(state->module_dir), state->trace);
        auto old_live = sandloader::layout::old_live(state->module_dir);
        if (auto attributes = GetFileAttributesW(old_live.c_str()); attributes != INVALID_FILE_ATTRIBUTES) {
            sandloader::live_cleanup::collect(old_live, state->trace);
            if (!(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) RemoveDirectoryW(old_live.c_str());
        }
    } catch (const std::exception& e) {
        sandloader::loading_ui::finish();
        fail_loader(state, e.what());
    } catch (...) {
        sandloader::loading_ui::finish();
        fail_loader(state, "unknown worker failure");
    }
    return 0;
}
