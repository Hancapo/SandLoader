#include "mods_ui.hpp"
#include "mods_menu.hpp"
#include "mods_image.hpp"
#include "core/native_ui.hpp"
#include <windows.h>
#include <MinHook.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>

namespace sandloader::mods_ui {
namespace {
struct FunctionGuard {
    std::size_t rva, size;
    const char* digest;
};
#include "mods_ui_profile.inc"
using PostLoad = void (*)(void*);
using Fill = std::intptr_t (*)(unsigned);
using Layout = std::intptr_t (*)(unsigned, unsigned, int, int, const std::uint32_t*);
using Text = const char* (*)(void*, unsigned, const char*);
using Trigger = std::intptr_t (*)(int, unsigned, unsigned);
Trigger trigger_original = nullptr;
Actions actions;
struct MovieResult {
    void* interface{};
    std::uint32_t type{}, reserved{};
    std::uint64_t value{};
};
struct Number {
    double value;
    std::uint32_t type = 1, reserved = 0;
    std::uint64_t unused = 0;
};
static_assert(sizeof(MovieResult) == 24 && sizeof(Number) == 24);
using Begin = bool (*)(unsigned, unsigned, const char*, int, MovieResult*);
using Parameter = void (*)(const Number*);
using String = void (*)(const char*, bool);
using End = void (*)(MovieResult*, unsigned, unsigned);
using Release = void (*)(void*, MovieResult*, std::uint64_t);
using MovieReady = bool (*)(const unsigned*);
using EnumValue = int (*)(const void*, const char*, const char**, int*);
using Member = bool (*)(void*, std::uint64_t, const char*, MovieResult*, bool);
using UserImage = void* (*)(const char*, void*, void*, void*);
using ImageConstruct = void* (*)(void*, int, unsigned, unsigned);
using InfoConstruct = void* (*)(void*, void*, bool);
using ImageRelease = void (*)(void*);
using InfoEvent = bool (*)(void*, const std::uint32_t*, const void*);
PostLoad post_load_original = nullptr;
Fill fill_original = nullptr;
Layout layout_original = nullptr;
Text text_original = nullptr;
Begin begin = nullptr;
Parameter parameter = nullptr;
String string_parameter = nullptr;
End end = nullptr;
Release release_result = nullptr;
MovieReady movie_ready = nullptr;
EnumValue enum_value = nullptr;
Member get_member = nullptr, set_member = nullptr;
UserImage user_image_original = nullptr;
ImageConstruct image_construct = nullptr;
InfoConstruct info_construct = nullptr;
ImageRelease image_release = nullptr;
InfoEvent info_event_original = nullptr;
mods_menu::Allocator allocator{};
std::uint8_t* image = nullptr;
Trace trace;
std::atomic<bool> enabled = false;
std::atomic<bool> inserted = false;
std::size_t selected = 0;
bool visible = false;
struct Entry {
    std::string name;
    std::vector<std::string> details;
    fs::path image;
    ModPackage package;
};
std::vector<Entry> entries;
std::mutex preview_mutex;
std::size_t preview_index = std::numeric_limits<std::size_t>::max();
std::optional<Preview> preview;
std::uint64_t details_generation = 0;
template <class T>
T& at(std::size_t rva) {
    return *reinterpret_cast<T*>(image + rva);
}
template <class T>
T function(std::size_t rva) {
    return reinterpret_cast<T>(image + rva);
}

class MovieCall {
    MovieResult result{};
    bool started = false;

public:
    explicit MovieCall(const char* method) {
        auto wrapper = image + 0x3dfca84;
        if (movie_ready(reinterpret_cast<const unsigned*>(wrapper)))
            started = begin(*reinterpret_cast<unsigned*>(wrapper), *reinterpret_cast<unsigned*>(wrapper + 4), method,
                            -1, &result);
    }
    MovieCall(const MovieCall&) = delete;
    ~MovieCall() {
        finish();
        if (result.type & 0x40) release_result(result.interface, &result, result.value);
    }
    const MovieResult& finish(bool immediate = false) {
        if (started) {
            end(&result, immediate, 0);
            started = false;
        }
        return result;
    }
    void number(int value) {
        if (started) {
            Number argument{static_cast<double>(value)};
            parameter(&argument);
        }
    }
    void text(const std::string& value) {
        if (started) string_parameter(value.c_str(), false);
    }
};
bool reset_details_scroll() {
    auto movie = at<unsigned>(0x3dfca84);
    if (movie >= 50) return false;
    auto lock = reinterpret_cast<CRITICAL_SECTION*>(image + 0x3e07098) + movie;
    EnterCriticalSection(lock);
    struct Unlock {
        CRITICAL_SECTION* lock;
        ~Unlock() { LeaveCriticalSection(lock); }
    } unlock{lock};
    MovieCall call("currentPage.column2.model.getCurrentView");
    auto& view = call.finish(true);
    if ((view.type & 0x8f) != 6 || !view.interface) return false;
    MovieResult container;
    bool reset = false;
    if (get_member(view.interface, view.value, "viewContainer", &container, false) && (container.type & 0x8f) == 8) {
        MovieResult zero{nullptr, 3, 0, 0};
        reset = set_member(container.interface, container.value, "_y", &zero, true);
    }
    if (container.type & 0x40) release_result(container.interface, &container, container.value);
    return reset;
}
bool info_event_hook(void* handler, const std::uint32_t* method, const void* args) {
    auto result = info_event_original(handler, method, args);
    auto owner = *reinterpret_cast<mods_menu::Screen**>(static_cast<char*>(handler) + 16);
    // This event follows DISPLAY_VIEW's scrollToBottom, even when population was queued.
    if (enabled.load(std::memory_order_acquire) && inserted && owner && owner->id == mods_menu::screen_id &&
        *method == 0x11b1b61a)
        trace("MODS UI details scroll reset={}", reset_details_scroll());
    return result;
}
// Call with preview_mutex held. Only the last selected image stays in our CPU cache.
void prepare_preview(std::size_t index) {
    if (preview_index == index) return;
    preview_index = index;
    preview.reset();
    if (entries[index].image.empty()) return;
    try {
        preview = read_preview(entries[index].image);
        trace("MODS UI preview decoded index={} size={}x{}", index, preview->width, preview->height);
    } catch (const std::exception& e) { trace("WARN MODS UI preview unavailable index={}: {}", index, e.what()); }
}
void* native_image(const Preview& pixels) {
    auto heap = at<void*>(0x4f1d7f8);
    if (!heap) return nullptr;
    auto allocate = reinterpret_cast<void* (*)(void*, std::size_t, void*)>((*static_cast<void***>(heap))[10]);
    auto storage = allocate(heap, 72, nullptr);
    if (!storage) return nullptr;
    std::unique_ptr<void, ImageRelease> bitmap(image_construct(storage, 1, pixels.width, pixels.height), image_release);
    auto bytes = static_cast<std::uint8_t*>(bitmap.get());
    auto data = *reinterpret_cast<void**>(bytes + 32);
    if (!data || *reinterpret_cast<unsigned*>(bytes + 28) != pixels.width * 4 ||
        *reinterpret_cast<unsigned*>(bytes + 40) != pixels.rgba.size())
        return nullptr;
    std::memcpy(data, pixels.rgba.data(), pixels.rgba.size());
    auto info = allocate(heap, 64, nullptr);
    return info ? info_construct(info, bitmap.get(), false) : nullptr;
}
struct ImageLoader {
    void** vtable;
    void* info;
};
void* load_own_image(ImageLoader* loader, const char*) { return loader->info; }
void* user_image_hook(const char* url, void* loader, void* log, void* heap) {
    constexpr std::string_view prefix = "img://sandloader/";
    if (enabled.load(std::memory_order_acquire) && url && std::string_view(url).starts_with(prefix)) {
        auto id = std::string_view(url).substr(prefix.size());
        std::size_t index{};
        auto parsed = std::from_chars(id.data(), id.data() + id.size(), index);
        if (parsed.ec == std::errc{} && parsed.ptr == id.data() + id.size() && index < entries.size()) {
            try {
                std::lock_guard lock(preview_mutex);
                prepare_preview(index);
                if (preview) {
                    void* vtable[]{nullptr, reinterpret_cast<void*>(&load_own_image)};
                    ImageLoader own{vtable, native_image(*preview)};
                    if (own.info) {
                        auto resource = user_image_original(url, &own, log, heap);
                        trace("MODS UI preview bound index={} size={}x{} success={}", index, preview->width,
                              preview->height, resource != nullptr);
                        return resource;
                    }
                }
            } catch (const std::exception& e) { trace("WARN MODS UI image binding failed: {}", e.what()); }
        }
    }
    return user_image_original(url, loader, log, heap);
}
void column(const char* method, int index) {
    MovieCall call(method);
    call.number(index);
}
void row(int column_index, int index, int target, int unique, int active, const std::string& label,
         const char* value = nullptr) {
    MovieCall call("SET_DATA_SLOT");
    call.number(column_index);
    call.number(index);
    call.number(target);
    call.number(unique);
    call.number(value ? 1 : 0);
    call.number(0);
    call.number(active);
    call.text(label);
    if (value) call.text(value);
}
ToggleState entry_toggle(std::size_t index) {
    return actions.toggle_state(index).value_or(ToggleState{entries[index].package.enabled, false, false});
}
void fill_mod(std::size_t index, bool update) {
    MovieCall call(update ? "UPDATE_SLOT" : "SET_DATA_SLOT");
    call.number(0);
    call.number(static_cast<int>(index));
    call.number(mods_menu::detail_id + 1000);
    call.number(static_cast<int>(index));
    call.number(1);
    call.number(0);
    call.number(1);
    call.text(entries[index].name);
    // A selectable name still opens details when its live control is unavailable.
    if (actions.toggle_state) {
        auto state = entry_toggle(index);
        call.text(toggle_label(state));
    } else
        call.text("");
}
void refresh_toggles() {
    for (std::size_t i = 0; i < entries.size(); ++i) fill_mod(i, true);
}
void fill_details() {
    column("SET_DATA_SLOT_EMPTY", 1);
    if (entries.empty()) {
        row(1, 0, -1, -1, 0, "No packaged mods installed.<br>Add a mod.json to each mod folder to list it here.");
    } else {
        std::string image_label = "No preview image";
        {
            std::lock_guard lock(preview_mutex);
            prepare_preview(selected);
            if (preview)
                image_label = std::format("<img src='img://sandloader/{}' width='{}' height='{}'>", selected,
                                          preview->width, preview->height);
        }
        row(1, 0, -1, -1, 0, image_label);
        auto details = actions.status ? mods_menu::describe(entries[selected].package, actions.status(selected))
                                      : entries[selected].details;
        for (std::size_t i = 0; i < details.size(); ++i) row(1, static_cast<int>(i + 1), -1, -1, 0, details[i]);
    }
    column("DISPLAY_DATA_SLOT", 1);
    ++details_generation;
}
std::intptr_t fill_hook(unsigned id) {
    if (!enabled.load(std::memory_order_acquire) || !inserted ||
        (id != mods_menu::screen_id && id != mods_menu::detail_id))
        return fill_original(id);
    try {
        visible = true;
        if (id == mods_menu::screen_id) {
            column("SET_DATA_SLOT_EMPTY", 0);
            if (entries.empty())
                row(0, 0, mods_menu::detail_id + 1000, 0, 1, "No packaged mods");
            else
                for (std::size_t i = 0; i < entries.size(); ++i) fill_mod(i, false);
            column("DISPLAY_DATA_SLOT", 0);
            trace("MODS UI list populated packages={}", entries.size());
        } else
            refresh_toggles();
        fill_details();
    } catch (const std::exception& e) { trace("WARN MODS UI population failed: {}", e.what()); }
    return 0;
}
std::intptr_t layout_hook(unsigned next, unsigned previous, int unique, int direction, const std::uint32_t* method) {
    visible = next == mods_menu::screen_id || next == mods_menu::detail_id;
    auto generation = details_generation;
    auto old_selected = selected;
    auto package_index = static_cast<unsigned>(unique);
    if (enabled.load(std::memory_order_acquire) && inserted && next == mods_menu::detail_id && unique >= 0 &&
        package_index < entries.size()) {
        selected = package_index;
        trace("MODS UI selected index={} name={}", selected, entries[selected].name);
    }
    auto result = layout_original(next, previous, unique, direction, method);
    // Highlight changes can keep the same layout, so the game need not repopulate it.
    if (enabled.load(std::memory_order_acquire) && inserted && next == mods_menu::detail_id &&
        generation == details_generation && (selected != old_selected || previous != next)) {
        try {
            refresh_toggles();
            fill_details();
        } catch (const std::exception& e) { trace("WARN MODS UI details failed: {}", e.what()); }
    }
    return result;
}
const char* text_hook(void* table, unsigned hash, const char* label) {
    if (enabled.load(std::memory_order_acquire) && inserted && hash == mods_menu::label_id) return "MODS";
    return text_original(table, hash, label);
}
std::intptr_t trigger_hook(int id, unsigned unique, unsigned next) {
    if (!enabled.load(std::memory_order_acquire) || !inserted || id != mods_menu::detail_id)
        return trigger_original(id, unique, next);
    auto index = static_cast<std::size_t>(unique);
    if (index < entries.size() && actions.toggle_state && actions.toggle) {
        try {
            auto state = entry_toggle(index);
            selected = index;
            if (state.available && !state.pending) actions.toggle(index);
            refresh_toggles();
            fill_details();
        } catch (const std::exception& e) { trace("WARN MODS UI toggle request failed: {}", e.what()); }
    }
    return 0;
}
int screen_enum(const char* name) {
    int status = 3;
    auto value = enum_value(image + 0x2892b70, name, nullptr, &status);
    if (status || value < 0) throw std::runtime_error("native menu enum unavailable");
    return value;
}
void post_load_hook(void* menu) {
    post_load_original(menu);
    if (menu != image + 0x3dfcf20 || !enabled.load(std::memory_order_acquire)) return;
    inserted = false;
    try {
        mods_menu::LayoutIds ids{screen_enum("MENU_UNIQUE_ID_HEADER"), screen_enum("MENU_UNIQUE_ID_SETTINGS"),
                                 screen_enum("MENU_UNIQUE_ID_INFO"), screen_enum("MENU_UNIQUE_ID_HOME_HELP")};
        auto& screens = at<mods_menu::Array<mods_menu::Screen>>(0x3dfcf30);
        trace("MODS UI parsed table screens={} capacity={} header={} info={} details={}", screens.count,
              screens.capacity, ids.header, ids.list_template, ids.detail_template);
        auto added = mods_menu::insert_tab(screens, ids, allocator);
        inserted = true;
        trace("MODS UI tab registered added={} screens={} packages={}", added, screens.count, entries.size());
    } catch (const std::exception& e) { trace("WARN MODS UI tab unavailable: {}", e.what()); }
}
}  // namespace

const char* toggle_label(const ToggleState& state) {
    if (state.pending) return "Applying...";
    if (!state.available) return "Unavailable";
    if (state.restart) return state.enabled ? "On (restart)" : "Off (restart)";
    return state.enabled ? "On" : "Off";
}
void refresh_status() noexcept {
    if (!enabled.load(std::memory_order_acquire) || !inserted || !visible) return;
    try {
        refresh_toggles();
        fill_details();
    } catch (const std::exception& e) { trace("WARN MODS UI status refresh failed: {}", e.what()); }
}
bool start(const fs::path& executable, const std::vector<ModPackage>& packages, const Trace& sink,
           Actions callbacks) noexcept {
    try {
        trace = sink;
        actions = std::move(callbacks);
        image = native_ui::supported_image(executable);
        if (!image) {
            trace("MODS UI skipped: unsupported executable identity");
            return false;
        }
        for (const auto& guard : mods_functions)
            if (!native_ui::function_matches(image, guard.rva, guard.size, guard.digest)) {
                trace("MODS UI skipped: runtime function differs rva=0x{:x}", guard.rva);
                return false;
            }
        if (at<mods_menu::Array<mods_menu::Screen>>(0x3dfcf30).count) {
            trace("MODS UI skipped: pause menu already initialized; restart with SandLoader loaded at startup");
            return false;
        }
        if (packages.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) return false;
        entries.clear();
        entries.reserve(packages.size());
        for (const auto& package : packages)
            entries.push_back(
                {mods_menu::display_text(package.name), mods_menu::describe(package), package.image, package});
        begin = function<Begin>(0x695b40);
        parameter = function<Parameter>(0x689f80);
        string_parameter = function<String>(0x5a0520);
        end = function<End>(0x695cd0);
        release_result = function<Release>(0x2081530);
        movie_ready = function<MovieReady>(0x5b7a60);
        enum_value = function<EnumValue>(0xae7750);
        get_member = function<Member>(0x2081700);
        set_member = function<Member>(0x2081910);
        image_construct = function<ImageConstruct>(0x20ba8b0);
        info_construct = function<InfoConstruct>(0x20d3a50);
        image_release = function<ImageRelease>(0x20baaf0);
        allocator = {function<decltype(allocator.allocate)>(0x18b0), function<decltype(allocator.release)>(0x18d0)};
        struct Hook {
            std::size_t rva;
            void* replacement;
            void** original;
        };
        Hook hooks[]{
            {0x5dad10, reinterpret_cast<void*>(&trigger_hook), reinterpret_cast<void**>(&trigger_original)},
            {0x5bb850, reinterpret_cast<void*>(&post_load_hook), reinterpret_cast<void**>(&post_load_original)},
            {0x5da190, reinterpret_cast<void*>(&fill_hook), reinterpret_cast<void**>(&fill_original)},
            {0x5f06c0, reinterpret_cast<void*>(&layout_hook), reinterpret_cast<void**>(&layout_original)},
            {0x51d620, reinterpret_cast<void*>(&text_hook), reinterpret_cast<void**>(&text_original)},
            {0x543fe0, reinterpret_cast<void*>(&info_event_hook), reinterpret_cast<void**>(&info_event_original)},
            {0x202e670, reinterpret_cast<void*>(&user_image_hook), reinterpret_cast<void**>(&user_image_original)}};
        auto status = MH_Initialize();
        if (status == MH_ERROR_ALREADY_INITIALIZED) status = MH_OK;
        std::size_t created = 0;
        for (auto& hook : hooks) {
            if (status != MH_OK) break;
            status = MH_CreateHook(image + hook.rva, hook.replacement, hook.original);
            if (status == MH_OK) {
                ++created;
                status = MH_QueueEnableHook(image + hook.rva);
            }
        }
        if (status == MH_OK) {
            enabled.store(true, std::memory_order_release);
            status = MH_ApplyQueued();
        }
        if (status != MH_OK) {
            enabled.store(false, std::memory_order_release);
            for (std::size_t i = 0; i < created; ++i) {
                MH_QueueDisableHook(image + hooks[i].rva);
                MH_DisableHook(image + hooks[i].rva);
            }
            trace("MODS UI skipped: hook setup status={}", static_cast<int>(status));
            return false;
        }
        trace("MODS UI hooks armed profile=Enhanced-1158.16 packages={} live_actions={}", entries.size(),
              static_cast<bool>(actions.toggle));
        return true;
    } catch (const std::exception& e) { trace("WARN MODS UI unavailable: {}", e.what()); } catch (...) {
        trace("WARN MODS UI unavailable");
    }
    return false;
}
}  // namespace sandloader::mods_ui
