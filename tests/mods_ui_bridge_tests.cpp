// Include the bridge to replace native entry points without exporting a test API from the ASI.
#include "runtime/mods_ui.cpp"
#include <iostream>
#include <map>
#include <stdexcept>

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
using namespace sandloader::mods_ui;
namespace {
struct Call {
    std::string method, text;
    std::vector<int> numbers;
    std::vector<std::string> texts;
};
std::vector<Call> calls;
Call pending;
unsigned forwarded = 0, resets = 0;
bool repopulate = false;
std::map<void*, std::size_t> image_allocations;
int allocation_budget = -1;
bool invalid_pitch = false;
template <class T>
T& field(void* ptr, std::size_t offset) {
    return *reinterpret_cast<T*>(static_cast<char*>(ptr) + offset);
}
void* fake_allocate_image(void*, std::size_t size, void*) {
    if (allocation_budget == 0) return nullptr;
    if (allocation_budget > 0) --allocation_budget;
    auto block = std::calloc(1, size);
    CHECK(block);
    image_allocations[block] = size;
    return block;
}
void fake_release_image(void* object) {
    CHECK(image_allocations.contains(object));
    if (--field<unsigned>(object, 8)) return;
    if (image_allocations.at(object) == 72)
        std::free(field<void*>(object, 32));
    else
        fake_release_image(field<void*>(object, 40));
    image_allocations.erase(object);
    std::free(object);
}
void* fake_construct_image(void* memory, int format, unsigned width, unsigned height) {
    CHECK(format == 1);
    field<unsigned>(memory, 8) = 1;
    field<unsigned>(memory, 28) = width * 4 + (invalid_pitch ? 4 : 0);
    field<void*>(memory, 32) = std::calloc(width * height, 4);
    field<unsigned>(memory, 40) = width * height * 4;
    return memory;
}
void* fake_construct_info(void* memory, void* bitmap, bool release_on_upload) {
    CHECK(!release_on_upload);
    field<unsigned>(memory, 8) = 1;
    field<void*>(memory, 40) = bitmap;
    ++field<unsigned>(bitmap, 8);
    return memory;
}
void* fake_pack_image(const char*, void* loader, void*, void*) {
    auto own = static_cast<ImageLoader*>(loader);
    auto get = reinterpret_cast<void* (*)(ImageLoader*, const char*)>(own->vtable[1]);
    auto info = get(own, nullptr);
    CHECK(info);
    auto bitmap = field<void*>(info, 40);
    auto pixels = static_cast<std::uint8_t*>(field<void*>(bitmap, 32));
    CHECK(pixels[0] == 255 && pixels[1] == 0 && pixels[2] == 0 && pixels[3] == 128);
    fake_release_image(info);
    return reinterpret_cast<void*>(0x1234);
}
bool fake_ready(const unsigned*) { return true; }
bool fake_begin(unsigned, unsigned, const char* method, int, MovieResult*) {
    pending = {method};
    return true;
}
void fake_number(const Number* number) { pending.numbers.push_back(static_cast<int>(number->value)); }
void fake_string(const char* text, bool convert) {
    CHECK(!convert);
    pending.text = text;
    pending.texts.push_back(text);
}
void fake_end(MovieResult* result, unsigned immediate, unsigned) {
    if (pending.method == "currentPage.column2.model.getCurrentView") {
        CHECK(immediate == 1);
        *result = {reinterpret_cast<void*>(1), 6, 0, 2};
    }
    calls.push_back(std::move(pending));
}
bool fake_get(void*, std::uint64_t, const char* member, MovieResult* result, bool display) {
    CHECK(std::string_view(member) == "viewContainer" && !display);
    *result = {reinterpret_cast<void*>(1), 8, 0, 3};
    return true;
}
bool fake_set(void*, std::uint64_t value, const char* member, MovieResult* number, bool display) {
    CHECK(value == 3 && display && std::string_view(member) == "_y" && number->type == 3 && number->value == 0);
    CHECK(reinterpret_cast<CRITICAL_SECTION*>(image + 0x3e07098)->RecursionCount > 0);
    ++resets;
    return true;
}
std::intptr_t fake_fill(unsigned) {
    ++forwarded;
    return 42;
}
std::intptr_t fake_trigger(int, unsigned, unsigned) {
    ++forwarded;
    return 44;
}
std::intptr_t fake_layout(unsigned next, unsigned, int, int, const std::uint32_t*) {
    if (repopulate) fill_hook(next);
    return 43;
}
const char* fake_text(void*, unsigned, const char*) { return "stock"; }
bool fake_event(void*, const std::uint32_t*, const void*) {
    ++forwarded;
    return true;
}
void* fake_image(const char*, void*, void*, void*) {
    ++forwarded;
    return nullptr;
}
unsigned post_load_calls = 0;
void* menu_allocate(std::size_t size, std::size_t) {
    auto ptr = std::calloc(1, size);
    CHECK(ptr);
    return ptr;
}
void menu_release(void* ptr) { std::free(ptr); }
int fake_enum(const void*, const char* name, const char**, int* status) {
    *status = 0;
    if (std::string_view(name) == "MENU_UNIQUE_ID_HEADER") return 28;
    if (std::string_view(name) == "MENU_UNIQUE_ID_SETTINGS") return 6;
    if (std::string_view(name) == "MENU_UNIQUE_ID_INFO") return 1;
    return 19;
}
void fake_post_load(void* object) {
    ++post_load_calls;
    if (object != image + 0x3dfcf20) return;
    using namespace sandloader::mods_menu;
    auto& table = at<Array<Screen>>(0x3dfcf30);
    table = {static_cast<Screen*>(menu_allocate(4 * sizeof(Screen), 16)), 4, 4, 0};
    for (unsigned i = 0; i < 4; ++i) table.data[i] = Screen{};
    table.data[0].id = 1;
    table.data[0].depth = 1;
    table.data[0].runtime = static_cast<Runtime*>(menu_allocate(sizeof(Runtime), 8));
    *table.data[0].runtime = Runtime{info_type};
    auto movie = static_cast<char*>(menu_allocate(22, 1));
    std::memcpy(movie, "PAUSE_MENU_PAGES_INFO", 22);
    table.data[0].movie = {movie, 21, 22, 0};
    table.data[1].id = 6;
    table.data[1].depth = 1;
    table.data[2].id = 19;
    table.data[2].depth = 2;
    table.data[3].id = 28;
    table.data[3].depth = 0;
    auto item = static_cast<Item*>(menu_allocate(sizeof(Item), 16));
    *item = Item{};
    item->target = 6;
    table.data[3].items = {item, 1, 1, 0};
}
void post_load_registration() {
    using namespace sandloader::mods_menu;
    inserted = false;
    post_load_original = fake_post_load;
    enum_value = fake_enum;
    allocator = {menu_allocate, menu_release};
    auto& table = at<Array<Screen>>(0x3dfcf30);
    CHECK(!table.count);
    post_load_hook(nullptr);
    CHECK(post_load_calls == 1 && !table.count && !inserted);
    post_load_hook(image + 0x3dfcf20);
    CHECK(post_load_calls == 2 && inserted && table.count == 6);
    for (const auto& screen : std::span(table.data, table.count)) {
        menu_release(screen.items.data);
        menu_release(screen.movie.data);
        menu_release(screen.runtime);
    }
    menu_release(table.data);
    table = {};
}
void run() {
    begin = fake_begin;
    parameter = fake_number;
    string_parameter = fake_string;
    end = fake_end;
    movie_ready = fake_ready;
    get_member = fake_get;
    set_member = fake_set;
    fill_original = fake_fill;
    layout_original = fake_layout;
    text_original = fake_text;
    info_event_original = fake_event;
    user_image_original = fake_image;
    enabled = true;
    inserted = true;
    post_load_registration();
    sandloader::ModPackage a, b;
    a.name = "First";
    b.name = "Second";
    b.description = std::string(16384, 'x');
    entries = {{a.name, sandloader::mods_menu::describe(a), {}}, {b.name, sandloader::mods_menu::describe(b), {}}};
    CHECK(fill_hook(10) == 42 && forwarded == 1 && calls.empty());
    CHECK(std::string_view(text_hook(nullptr, 10, nullptr)) == "stock");
    CHECK(std::string_view(text_hook(nullptr, sandloader::mods_menu::label_id, nullptr)) == "MODS");
    fill_hook(sandloader::mods_menu::screen_id);
    auto first = std::find_if(calls.begin(), calls.end(), [](const auto& c) {
        return !c.texts.empty() && c.texts[0] == "First" && c.numbers[0] == 0;
    });
    CHECK(first != calls.end() &&
          first->numbers == std::vector<int>({0, 0, sandloader::mods_menu::detail_id + 1000, 0, 1, 0, 1}));
    auto generation = details_generation;
    layout_hook(sandloader::mods_menu::detail_id, sandloader::mods_menu::detail_id, 1, 0, nullptr);
    CHECK(selected == 1 && details_generation == generation + 1);
    std::string description;
    for (const auto& c : calls)
        if (!c.text.empty() && c.text.front() == 'x') {
            CHECK(c.text.size() <= 2048);
            description += c.text;
        }
    CHECK(description == b.description);
    generation = details_generation;
    layout_hook(sandloader::mods_menu::detail_id, sandloader::mods_menu::detail_id, 1, 0, nullptr);
    layout_hook(sandloader::mods_menu::detail_id, sandloader::mods_menu::detail_id, 999, 0, nullptr);
    layout_hook(10, 10, 0, 0, nullptr);
    CHECK(selected == 1 && details_generation == generation);
    repopulate = true;
    layout_hook(sandloader::mods_menu::detail_id, sandloader::mods_menu::screen_id, 0, 0, nullptr);
    CHECK(selected == 0 && details_generation == generation + 1);
    repopulate = false;
    unsigned toggles = 0;
    trigger_original = fake_trigger;
    actions.toggle = [&](std::size_t index) {
        CHECK(index == 1);
        ++toggles;
    };
    actions.status = [](std::size_t) { return "Enabled. Select to disable this mod."; };
    ToggleState state{true, true, false};
    actions.toggle_state = [&](std::size_t) { return std::optional(state); };
    calls.clear();
    fill_hook(sandloader::mods_menu::screen_id);
    CHECK(std::any_of(calls.begin(), calls.end(), [](const auto& c) {
        return c.method == "SET_DATA_SLOT" && c.texts == std::vector<std::string>({"Second", "On"}) &&
               c.numbers == std::vector<int>({0, 1, sandloader::mods_menu::detail_id + 1000, 1, 1, 0, 1});
    }));
    CHECK(std::count_if(calls.begin(), calls.end(), [](const auto& c) {
              return c.method == "SET_DATA_SLOT" && c.numbers[0] == 0;
          }) == 2);  // Exactly one row per package; no separate Enabled rows.
    CHECK(trigger_hook(123, 1, 0) == 44 && toggles == 0);
    layout_hook(sandloader::mods_menu::detail_id, sandloader::mods_menu::detail_id, 1, 0, nullptr);
    CHECK(toggles == 0);
    selected = 0;
    CHECK(trigger_hook(sandloader::mods_menu::detail_id, 1, 0) == 0 && toggles == 1 && selected == 1);
    CHECK(trigger_hook(sandloader::mods_menu::detail_id, 999, 0) == 0 && toggles == 1);
    state = {true, false, true};
    calls.clear();
    refresh_status();
    CHECK(std::any_of(calls.begin(), calls.end(),
                      [](const auto& c) { return c.method == "UPDATE_SLOT" && c.text == "Applying..."; }));
    trigger_hook(sandloader::mods_menu::detail_id, 1, 0);
    CHECK(toggles == 1);
    state = {false, true, false};
    calls.clear();
    refresh_status();
    CHECK(std::any_of(calls.begin(), calls.end(),
                      [](const auto& c) { return c.method == "UPDATE_SLOT" && c.text == "Off"; }));
    repopulate = true;
    calls.clear();
    layout_hook(sandloader::mods_menu::detail_id, sandloader::mods_menu::screen_id, 1, 0, nullptr);
    CHECK(std::any_of(calls.begin(), calls.end(),
                      [](const auto& c) { return c.method == "UPDATE_SLOT" && c.text == "Off"; }));
    repopulate = false;
    state = {true, false, false};
    calls.clear();
    refresh_status();
    CHECK(std::any_of(calls.begin(), calls.end(), [](const auto& c) {
        return c.method == "UPDATE_SLOT" && c.text == "Unavailable" && c.numbers.back() == 1;
    }));
    trigger_hook(sandloader::mods_menu::detail_id, 1, 0);
    CHECK(toggles == 1);
    // Restart-only packages stay selectable; a saved choice that differs from the running game is marked.
    auto shown = [&](std::string_view text) {
        return std::any_of(calls.begin(), calls.end(),
                           [&](const auto& c) { return c.method == "UPDATE_SLOT" && c.text == text; });
    };
    state = {true, true, false, false};
    calls.clear();
    refresh_status();
    CHECK(shown("On"));
    trigger_hook(sandloader::mods_menu::detail_id, 1, 0);
    CHECK(toggles == 2);
    state = {false, true, false, true};
    calls.clear();
    refresh_status();
    CHECK(shown("Off (restart)") && !shown("Off"));
    trigger_hook(sandloader::mods_menu::detail_id, 1, 0);
    CHECK(toggles == 3);
    state = {true, true, false, false};
    calls.clear();
    refresh_status();
    CHECK(shown("On") && !shown("On (restart)"));
    state = {true, true, false, true};
    calls.clear();
    refresh_status();
    CHECK(shown("On (restart)"));
    // A queued change or a busy engine hides the marker; the row cannot be selected then.
    state = {true, true, true, true};
    calls.clear();
    refresh_status();
    CHECK(shown("Applying..."));
    trigger_hook(sandloader::mods_menu::detail_id, 1, 0);
    CHECK(toggles == 3);
    state = {true, false, false, true};
    calls.clear();
    refresh_status();
    CHECK(shown("Unavailable"));
    trigger_hook(sandloader::mods_menu::detail_id, 1, 0);
    CHECK(toggles == 3);
    // Labels stay within the widest stock value ("Unavailable"/"Applying...") plus two characters.
    for (bool enabled : {false, true})
        for (bool available : {false, true})
            for (bool busy : {false, true})
                for (bool restart : {false, true})
                    CHECK(std::strlen(toggle_label({enabled, available, busy, restart})) <= 13);
    actions = {};
    sandloader::mods_menu::Screen owner;
    owner.id = sandloader::mods_menu::screen_id;
    struct Handler {
        void* vtable{};
        std::uint64_t reserved{};
        sandloader::mods_menu::Screen* owner;
    } handler{nullptr, 0, &owner};
    std::uint32_t event = 0x11b1b61a;
    CHECK(info_event_hook(&handler, &event, nullptr) && resets == 1);
    owner.id = 1;
    info_event_hook(&handler, &event, nullptr);
    CHECK(resets == 1);
    owner.id = sandloader::mods_menu::screen_id;
    event = 123;
    info_event_hook(&handler, &event, nullptr);
    CHECK(resets == 1);
    auto count = forwarded;
    user_image_hook("img://game/original", nullptr, nullptr, nullptr);
    user_image_hook("img://sandloader/-1", nullptr, nullptr, nullptr);
    user_image_hook("img://sandloader/999", nullptr, nullptr, nullptr);
    user_image_hook("img://sandloader/0/../anything", nullptr, nullptr, nullptr);
    CHECK(forwarded == count + 4);
    void* heap_vtable[11]{};
    heap_vtable[10] = reinterpret_cast<void*>(&fake_allocate_image);
    void** heap = heap_vtable;
    at<void*>(0x4f1d7f8) = &heap;
    image_construct = fake_construct_image;
    info_construct = fake_construct_info;
    image_release = fake_release_image;
    Preview pixels{1, 1, {255, 0, 0, 128}};
    for (int budget = 0; budget < 2; ++budget) {
        allocation_budget = budget;
        CHECK(!native_image(pixels) && image_allocations.empty());
    }
    allocation_budget = -1;
    invalid_pitch = true;
    CHECK(!native_image(pixels) && image_allocations.empty());
    invalid_pitch = false;
    preview_index = 0;
    preview = pixels;
    user_image_original = fake_pack_image;
    CHECK(user_image_hook("img://sandloader/0", nullptr, nullptr, nullptr) == reinterpret_cast<void*>(0x1234));
    CHECK(image_allocations.empty());
    entries.clear();
    selected = 0;
    calls.clear();
    fill_hook(sandloader::mods_menu::screen_id);
    CHECK(std::any_of(calls.begin(), calls.end(), [](const auto& c) { return c.text == "No packaged mods"; }));
    enabled = false;
    calls.clear();
    CHECK(fill_hook(sandloader::mods_menu::screen_id) == 42 && calls.empty());
}
}  // namespace
int main() {
    image = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 0x4f1d800, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!image) return 1;
    auto lock = reinterpret_cast<CRITICAL_SECTION*>(image + 0x3e07098);
    InitializeCriticalSection(lock);
    int result = 0;
    try {
        run();
        std::cout << "menu callback routing, selection, scrolling and empty catalog passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        result = 1;
    }
    DeleteCriticalSection(lock);
    VirtualFree(image, 0, MEM_RELEASE);
    return result;
}
