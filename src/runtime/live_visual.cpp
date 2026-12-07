#include "live_visual.hpp"
#include "core/native_ui.hpp"
#include "game/native_package_runtime.hpp"
#include "sandloader/package_state.hpp"
#include <windows.h>
#include <MinHook.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>

namespace sandloader::live_visual {
namespace {
struct Value {
    std::uint32_t hash;
    float value;
    bool operator==(const Value&) const = default;
};
struct Table {
    std::uint64_t initialized;
    Value* values;
    std::uint16_t count, capacity;
    std::uint32_t padding;
};
static_assert(sizeof(Table) == 24 && sizeof(Value) == 8);
using Load = bool (*)(Table*, const char*);
using Reload = bool (*)();
using Parse = bool (*)(void*, const char*, Value*);
using Safe = void (*)(void*);
using Sort = void (*)(Value*, Value*, std::int64_t);
Load load_original = nullptr;
Reload reload = nullptr;
Parse parse_line = nullptr;
Safe safe_original = nullptr;
Sort sort_values = nullptr;
void* (*allocate)(std::size_t, std::size_t) = nullptr;
void (*release)(void*) = nullptr;
Table* table = nullptr;
thread_local Table* staged = nullptr;
std::mutex mutex, table_mutex;
constexpr std::string_view visual_path = "commoncrc:/data/visualsettings.dat";
NativePackageRuntime* packages = nullptr;
// The visualsettings.dat GTA's live mounts resolve in the running generation (prepare; tests substitute it).
std::function<std::optional<PackageFile>()> mounted;
std::vector<Value> expected, active;
Trace trace;
std::function<void()> changed;
std::string unavailable = "Live visual settings are not ready";
// checked: the startup table was compared once (verified: it matched). Packages tick only once it was checked.
bool checked = false, verified = false, session_changed = false;

std::vector<Value> parse(const Bytes& bytes) {
    if (bytes.empty() || bytes.size() > 1024 * 1024 || std::find(bytes.begin(), bytes.end(), 0) != bytes.end())
        throw std::runtime_error("visualsettings.dat is empty, oversized or contains NUL");
    std::string text(bytes.begin(), bytes.end());
    std::vector<Value> values;
    for (std::size_t start = 0; start < text.size();) {
        auto end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        auto line = text.substr(start, end - start);
        start = end + 1;
        // GTA's ReadLine 0x4F84E0 turns CR into NUL before normalizing: nothing after a CR belongs to the line.
        if (auto cr = line.find('\r'); cr != std::string::npos) line.erase(cr);
        for (auto& ch : line)
            if (static_cast<unsigned char>(ch) < 0x20 || ch == ',') ch = ' ';
        auto first = line.find_first_not_of(' ');
        if (first == std::string::npos) continue;
        line.erase(0, first);
        if (line.front() == '#' || line.front() == ',' || line.front() == '/') continue;
        auto split = line.find(' ');
        if (line.size() >= 512 || (split != std::string::npos && split >= 256))
            throw std::runtime_error("invalid visualsettings.dat key or line length");
        // GTA skips bare keys without a separator. Stock update.rpf contains ".0\r\n": a bare key once the CR is cut.
        if (split == std::string::npos) continue;
        auto value_start = line.find_first_not_of(' ', split);
        // "key " with a real separator but no value: atof on an empty value produces a legal zero entry.
        if (value_start != std::string::npos) {
            auto begin = line.data() + value_start;
            if (*begin == '+') ++begin;
            float number{};
            auto parsed = std::from_chars(begin, line.data() + line.size(), number);
            if (parsed.ec != std::errc{} || !std::isfinite(number))
                throw std::runtime_error("invalid visualsettings.dat number");
            std::string_view tail(parsed.ptr, line.data() + line.size() - parsed.ptr);
            if (!tail.empty() && (tail.front() == 'f' || tail.front() == 'F')) tail.remove_prefix(1);
            auto extra = tail.find_first_not_of(' ');
            if (extra != std::string_view::npos && tail[extra] != '#' && tail[extra] != '/')
                throw std::runtime_error("unexpected visualsettings.dat value suffix");
        }
        Value entry{};
        if (!parse_line(nullptr, line.c_str(), &entry) || !std::isfinite(entry.value))
            throw std::runtime_error("GTA rejected a visualsettings.dat line");
        values.push_back(entry);
    }
    if (values.empty() || values.size() > 65535) throw std::runtime_error("invalid visualsettings.dat entry count");
    // Duplicate keys are legal; GTA's exact sort determines their lookup order.
    sort_values(values.data(), values.data() + values.size(), values.size());
    return values;
}
Table make_table(const std::vector<Value>& values) {
    auto memory = static_cast<Value*>(allocate(values.size() * sizeof(Value), 16));
    if (!memory) throw std::bad_alloc();
    std::copy(values.begin(), values.end(), memory);
    return {1, memory, static_cast<std::uint16_t>(values.size()), static_cast<std::uint16_t>(values.size()), 0};
}
bool load_hook(Table* object, const char* path) {
    if (object != table || !path || std::string_view(path) != "commoncrc:/data/visualsettings.dat")
        return load_original(object, path);
    if (staged) {
        *object = *staged;
        staged = nullptr;
        return true;
    }
    {
        std::lock_guard lock(table_mutex);
        if (session_changed) {
            try {
                auto next = make_table(active);
                auto old = object->values;
                *object = next;
                release(old);
                return true;
            } catch (const std::exception& e) {
                trace("ERROR LIVE visualsettings reload retained previous table: {}", e.what());
                return false;
            }
        }
    }
    return load_original(object, path);
}
bool matches(const std::vector<Value>& values) {
    return table && (table->initialized & 0xff) && table->values && table->count == values.size() &&
           table->count <= table->capacity && std::equal(values.begin(), values.end(), table->values);
}
void apply(const Bytes& bytes) {
    // Mods that change visualsettings.dat are restart-only then (refuse_visual); this also stops any other caller.
    if (!verified) throw std::runtime_error("live visualsettings switching is unavailable: " + unavailable);
    auto values = parse(bytes);
    auto next = make_table(values);
    auto old = *table;
    staged = &next;
    auto loaded = reload();
    auto consumed = staged == nullptr;
    staged = nullptr;
    if (!loaded || !consumed) {
        *table = old;
        release(next.values);
        throw std::runtime_error("native visualsettings reload did not accept the staged table");
    }
    release(old.values);
    {
        std::lock_guard lock(table_mutex);
        active = std::move(values);
        session_changed = true;
    }
}
void safe_hook(void* self) {
    safe_original(self);
    bool check = false, notify = false;
    {
        std::lock_guard lock(mutex);
        if (!mounted) return;
        check = !checked && (table->initialized & 0xff);
    }
    if (check) {
        // Compared with the file the native mounts resolve now: the same bytes a package switch replaces. Read
        // outside the UI lock, since reading takes the native mount lock.
        std::string error, source;
        std::vector<Value> values;
        try {
            auto file = mounted();
            if (!file) throw std::runtime_error("no mounted visualsettings.dat");
            source = file->archive_path;
            values = parse(file->bytes);
            if (!matches(values))
                throw std::runtime_error(
                    std::format("GTA's startup table ({} entries) differs from the mounted {} ({} entries)",
                                table->count, source, values.size()));
        } catch (const std::exception& e) { error = e.what(); }
        {
            std::lock_guard lock(mutex);
            checked = true;
            notify = true;
            if (error.empty()) {
                expected = std::move(values);
                verified = true;
                unavailable.clear();
            } else
                unavailable = error;
        }
        if (error.empty())
            trace("LIVE visualsettings ready entries={} source={}", expected.size(), source);
        else {
            // Never switch visualsettings.dat over a table we could not reproduce; every other kind of switch stays.
            trace("ERROR LIVE visualsettings: {}; mods that change visualsettings.dat switch only after a restart",
                  error);
            if (packages) packages->refuse_visual(error);
        }
    }
    // Package work invokes native parsers/streaming; UI callbacks must never hold it up.
    if (packages && checked) notify = packages->tick() || notify;
    if (notify && changed) changed();
}
}  // namespace
// Packages exist whenever the runtime does; without it there is nothing to switch.
std::string status(std::size_t index) {
    std::lock_guard lock(mutex);
    return packages ? packages->status(index) : unavailable;
}
void request(std::size_t index) {
    std::lock_guard lock(mutex);
    if (packages) packages->request(index);
}
std::optional<mods_ui::ToggleState> toggle_state(std::size_t index) {
    std::lock_guard lock(mutex);
    if (packages) return packages->toggle_state(index);
    return std::nullopt;
}
void prepare(const fs::path& executable, const fs::path& root, const fs::path& ini, const Discovery& discovery,
             const BuildResult& build, const Trace& sink, std::function<void()> on_changed) noexcept {
    try {
        trace = sink;
        auto image = native_ui::supported_image(executable);
        if (!image) return;
        struct Guard {
            std::size_t rva, size;
            const char* digest;
        };
        Guard guards[]{{0x18b0, 18, "f4878e2e3fb82d6fa2036d0bee9c719be53cecf15a90a4e04b1ccf867349b6e3"},
                       {0x18d0, 97, "86d77611b619e083e10e2e4f04ddc8ca4bf815175f27969a82fd5998a2c0dae9"},
                       {0x1c2ddc0, 199, "e6122394bbc60ceb53879875c8d29a0fbd883f91c61b0247b40c3c65ee18a2b0"},
                       {0x1c2d9f0, 731, "8ff30a1c72c0d98492bddb3cf894a0826908b1132dcc0bcd4ea6f1bc519614d8"},
                       {0x1c2dcd0, 227, "a5b60bfd1817a748f43e519584df927f5550f1f0d3a85aba8a62624a1fd3a128"},
                       {0x1c311e0, 731, "0f37b9a865cc784578f33cb04c80109507273c00e95158e8cb7c6e0f615eeb76"},
                       {0x32db90, 1032, "c65c3af140e139747271dc15d2e9061571d0d7b0dcb641eb8203cfef2b403b28"},
                       {0x926df0, 237, "6fcf9bde3a73635e4573a775657538a878cc56d172d80a71f5e7e2aae0026a64"}};
        for (const auto& guard : guards)
            if (!native_ui::function_matches(image, guard.rva, guard.size, guard.digest))
                throw std::runtime_error(std::format("unsupported live visualsettings function RVA {:x}", guard.rva));
        if (discovery.packages.empty()) return;
        table = reinterpret_cast<Table*>(image + 0x481c950);
        reload = reinterpret_cast<Reload>(image + 0x1c2ddc0);
        parse_line = reinterpret_cast<Parse>(image + 0x1c2dcd0);
        sort_values = reinterpret_cast<Sort>(image + 0x1c311e0);
        allocate = reinterpret_cast<decltype(allocate)>(image + 0x18b0);
        release = reinterpret_cast<decltype(release)>(image + 0x18d0);
        auto runtime = std::make_unique<NativePackageRuntime>(image, root, ini, discovery, build, trace, apply);
        auto mh = MH_Initialize();
        if (mh != MH_OK && mh != MH_ERROR_ALREADY_INITIALIZED)
            throw std::runtime_error("live visualsettings hook initialization failed");
        if (MH_CreateHook(image + 0x1c2d9f0, reinterpret_cast<void*>(&load_hook),
                          reinterpret_cast<void**>(&load_original)) != MH_OK)
            throw std::runtime_error("live visualsettings load hook unavailable");
        if (MH_CreateHook(image + 0x32db90, reinterpret_cast<void*>(&safe_hook),
                          reinterpret_cast<void**>(&safe_original)) != MH_OK) {
            MH_RemoveHook(image + 0x1c2d9f0);
            throw std::runtime_error("live visualsettings safe callback unavailable");
        }
        if (MH_EnableHook(image + 0x1c2d9f0) != MH_OK || MH_EnableHook(image + 0x32db90) != MH_OK) {
            MH_DisableHook(image + 0x1c2d9f0);
            MH_DisableHook(image + 0x32db90);
            throw std::runtime_error("live visualsettings hooks could not be enabled");
        }
        {
            std::lock_guard lock(mutex);
            changed = std::move(on_changed);
            // Native devices and in-flight recovery must remain alive for the process.
            packages = runtime.release();
            mounted = [runtime = packages] { return runtime->mounted(visual_path); };
        }
        trace("LIVE visualsettings hooks armed; waiting for native baseline validation");
    } catch (const std::exception& e) {
        std::lock_guard lock(mutex);
        unavailable = e.what();
        trace("WARN LIVE visualsettings unavailable: {}", e.what());
    }
}
}  // namespace sandloader::live_visual
