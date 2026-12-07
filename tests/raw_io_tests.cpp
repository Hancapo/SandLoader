#include "runtime/windows_loader.cpp"
#include "runtime/windows_loader_hooks.cpp"
#include "runtime/windows_loader_worker.cpp"
#include "sandloader/raw_io.hpp"
#include "fixtures.hpp"
#include <iostream>
#include <thread>
#include <random>
using namespace windows_loader_detail;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
// The test invokes the real file hooks directly; no UI or game process is started.
namespace sandloader::loading_ui {
bool start(const fs::path&, bool, const Trace&) noexcept { return false; }
void update(std::string_view) noexcept {}
void patch_read(std::string_view) noexcept {}
void finish() noexcept {}
}  // namespace sandloader::loading_ui
namespace sandloader::mods_ui {
bool start(const fs::path&, const std::vector<ModPackage>&, const Trace&, Actions) noexcept { return false; }
void refresh_status() noexcept {}
}  // namespace sandloader::mods_ui
namespace sandloader::live_visual {
void prepare(const fs::path&, const fs::path&, const fs::path&, const Discovery&, const BuildResult&, const Trace&,
             std::function<void()>) noexcept {}
std::string status(std::size_t) { return {}; }
void request(std::size_t) {}
std::optional<mods_ui::ToggleState> toggle_state(std::size_t) { return {}; }
}  // namespace sandloader::live_visual
namespace sandloader::native_interiors {
bool arm(const fs::path&, const Discovery&, const Trace&) noexcept { return false; }
}  // namespace sandloader::native_interiors
namespace sandloader::native_change_sets {
bool arm(const fs::path&, const Discovery&, const Trace&) noexcept { return false; }
}  // namespace sandloader::native_change_sets
int main() {
    try {
        auto root =
            sandloader::fs::temp_directory_path() / ("sandloader-raw-" + std::to_string(std::random_device{}()));
        write_file(root / "base.rpf", {'O', 'R', 'I', 'G', 'I', 'N', 'A', 'L'});
        write_file(root / "whole.rpf", {'B', 'A', 'S', 'E'});
        write_file(root / "replacement.bin", {'R', 'E', 'D', 'I', 'R', 'E', 'C', 'T'});
        write_file(root / "rpf.cache", {'R', 'A', 'W'});
        write_file(root / "cache.bin", {'N', 'E', 'W'});
        State state;
        state.ready = true;
        state.enhanced = true;
        state.report_virtual_sizes = true;
        state.discovery.watched = {"base.rpf"};
        state.discovery.redirects.emplace("whole.rpf", root / "replacement.bin");
        state.patches.push_back({"base.rpf", {{0, {'P', 'A', 'T', 'C', 'H', 'E', 'D', '!'}}}, 8, 16});
        state.patched_cache = root / "cache.bin";
        global_state.store(&state);
        auto ntdll = GetModuleHandleW(L"ntdll.dll");
        original_nt_open = reinterpret_cast<NtOpen>(GetProcAddress(ntdll, "NtOpenFile"));
        original_nt_create = reinterpret_cast<NtCreate>(GetProcAddress(ntdll, "NtCreateFile"));
        original_nt_query = reinterpret_cast<NtQuery>(GetProcAddress(ntdll, "NtQueryInformationFile"));
        CHECK(original_nt_open && original_nt_create && original_nt_query);
        auto open = [&](const char* name) {
            return hook_create_w((root / name).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0,
                                 nullptr);
        };
        auto contents = [&](HANDLE file) {
            CHECK(file != INVALID_HANDLE_VALUE);
            LARGE_INTEGER zero{};
            CHECK(SetFilePointerEx(file, zero, nullptr, FILE_BEGIN));
            char bytes[8]{};
            DWORD count = 0;
            CHECK(hook_read(file, bytes, 8, &count, nullptr));
            return std::string(bytes, count);
        };
        auto read = [&](const char* name) {
            auto file = open(name);
            auto result = contents(file);
            CHECK(hook_close(file));
            return result;
        };
        auto native_read = [&](bool create) {
            auto path = L"\\??\\" + (root / "whole.rpf").wstring();
            UNICODE_STRING name{static_cast<USHORT>(path.size() * 2), static_cast<USHORT>((path.size() + 1) * 2),
                                path.data()};
            OBJECT_ATTRIBUTES attributes{sizeof(OBJECT_ATTRIBUTES), nullptr, &name,
                                         OBJ_CASE_INSENSITIVE,      nullptr, nullptr};
            IO_STATUS_BLOCK io{};
            HANDLE file = nullptr;
            auto access = FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE;
            auto options = FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE;
            auto status = create ? hook_nt_create(&file, access, &attributes, &io, nullptr, 0, FILE_SHARE_READ,
                                                  FILE_OPEN, options, nullptr, 0)
                                 : hook_nt_open(&file, access, &attributes, &io, FILE_SHARE_READ, options);
            CHECK(status == 0 && name.Buffer == path.data());
            auto result = contents(file);
            CHECK(hook_close(file));
            return result;
        };
        auto existing = open("base.rpf");
        CHECK(contents(existing) == "PATCHED!");
        CHECK(read("whole.rpf") == "REDIRECT" && read("rpf.cache") == "NEW");
        CHECK(native_read(false) == "REDIRECT" && native_read(true) == "REDIRECT");
        HANDLE raw = INVALID_HANDLE_VALUE;
        {
            sandloader::RawFileScope scope;
            CHECK(sandloader::raw_file_io());
            CHECK(contents(existing) == "ORIGINAL");
            LARGE_INTEGER size{};
            CHECK(hook_size(existing, &size) && size.QuadPart == 8);
            CHECK(read("whole.rpf") == "BASE" && read("rpf.cache") == "RAW");
            CHECK(native_read(false) == "BASE" && native_read(true) == "BASE");
            IO_STATUS_BLOCK io{};
            std::uint64_t standard[3]{};
            CHECK(hook_nt_query(existing, &io, standard, sizeof(standard), static_cast<FILE_INFORMATION_CLASS>(5)) ==
                      0 &&
                  standard[1] == 8);
            WIN32_FILE_ATTRIBUTE_DATA info{};
            CHECK(hook_attributes_ex_w((root / "whole.rpf").c_str(), GetFileExInfoStandard, &info) &&
                  info.nFileSizeLow == 4);
            try {
                sandloader::RawFileScope nested;
                throw 1;
            } catch (int) {}
            CHECK(sandloader::raw_file_io());
            bool thread_ok = false;
            std::thread([&] { thread_ok = !sandloader::raw_file_io() && read("base.rpf") == "PATCHED!"; }).join();
            CHECK(thread_ok);
            raw = open("base.rpf");
            CHECK(contents(raw) == "ORIGINAL");
        }
        CHECK(!sandloader::raw_file_io() && contents(existing) == "PATCHED!");
        LARGE_INTEGER restored_size{};
        CHECK(hook_size(existing, &restored_size) && restored_size.QuadPart == 16);
        CHECK(contents(raw) == "ORIGINAL");  // A builder handle must remain untracked after its scope ends.
        CHECK(hook_close(raw) && hook_close(existing));
        CHECK(read("whole.rpf") == "REDIRECT" && read("rpf.cache") == "NEW");
        CHECK(native_read(false) == "REDIRECT" && native_read(true) == "REDIRECT");
        global_state.store(nullptr);
        bool observed_scope = false, unscoped = false;
        auto built =
            sandloader::build_patches(root, {}, root / "build", false, sandloader::Trace([&](std::string_view) {
                                          observed_scope = true;
                                          unscoped = unscoped || !sandloader::raw_file_io();
                                      }));
        CHECK(observed_scope && !unscoped && !sandloader::raw_file_io() && built.failed_archives.empty());
        std::cout << "Raw builder I/O, redirects, cache, sizes, nested scopes and thread isolation passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
