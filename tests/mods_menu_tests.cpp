#include "runtime/mods_menu.hpp"
#include "runtime/mods_ui.hpp"
#include "core/native_ui.hpp"
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <set>
#include <stdexcept>

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
using namespace sandloader::mods_menu;
namespace {
std::set<void*> allocated;
int fail_after = -1;
void* allocate(std::size_t size, std::size_t) {
    if (fail_after == 0) return nullptr;
    if (fail_after > 0) --fail_after;
    auto p = std::calloc(1, size);
    if (p) allocated.insert(p);
    return p;
}
void release(void* p) {
    if (!p) return;
    CHECK(allocated.erase(p) == 1);
    std::free(p);
}
constexpr Allocator allocator{allocate, release};
constexpr LayoutIds ids{28, 6, 1, 19};
template <class T>
Array<T> make_array(std::uint16_t count) {
    return {static_cast<T*>(allocate(sizeof(T) * count, alignof(T))), count, count, 0};
}
struct Fixture {
    Array<Screen> screens = make_array<Screen>(4);
    Fixture() {
        for (int i = 0; i < 4; ++i) screens.data[i] = Screen{};
        screens.data[0].id = 1;
        screens.data[0].depth = 1;
        screens.data[0].flags = 0x2000;
        screens.data[0].scroll_flags = 3;
        screens.data[0].movie = make_array<char>(22);
        std::memcpy(screens.data[0].movie.data, "PAUSE_MENU_PAGES_INFO", 21);
        screens.data[0].movie.count = 21;
        screens.data[0].runtime = static_cast<Runtime*>(allocate(sizeof(Runtime), 8));
        *screens.data[0].runtime = Runtime{info_type};
        screens.data[1].id = 6;
        screens.data[1].depth = 1;
        screens.data[2].id = 19;
        screens.data[2].depth = 2;
        screens.data[3].id = 28;
        screens.data[3].depth = 0;
        screens.data[3].items = make_array<Item>(3);
        screens.data[3].items.data[0].target = 0;
        screens.data[3].items.data[1].target = 6;
        screens.data[3].items.data[2].target = 5;
        screens.data[3].items.data[1].text = 123;
    }
    ~Fixture() {
        fail_after = -1;
        for (auto& s : std::span(screens.data, screens.count)) {
            release(s.items.data);
            release(s.movie.data);
            release(s.runtime);
        }
        release(screens.data);
    }
    Screen& find(int id) {
        for (auto& s : std::span(screens.data, screens.count))
            if (s.id == id) return s;
        throw std::runtime_error("screen missing");
    }
};
void insertion() {
    Fixture f;
    auto stock_movie = f.find(1).movie.data;
    auto stock_runtime = f.find(1).runtime;
    CHECK(insert_tab(f.screens, ids, allocator));
    CHECK(f.screens.count == 6 && f.screens.capacity >= 6);
    for (unsigned i = 1; i < f.screens.count; ++i) CHECK(f.screens.data[i - 1].id < f.screens.data[i].id);
    auto& header = f.find(28);
    CHECK(header.items.count == 4);
    CHECK(header.items.data[1].target == 6 && header.items.data[1].text == 123);
    CHECK(header.items.data[2].target == screen_id && header.items.data[2].text == label_id);
    CHECK(header.items.data[2].action == 1 && header.items.data[3].target == 5);
    auto& root = f.find(screen_id);
    auto& detail = f.find(detail_id);
    CHECK(root.depth == 1 && root.flags == 0x2000 && root.items.count == 1 && root.items.data[0].action == 4);
    CHECK(!root.handler && !root.buttons && !root.context_menu);
    CHECK(root.runtime && root.runtime != stock_runtime);
    CHECK(root.runtime->type == info_type && root.runtime->sorted == 1);
    CHECK(!root.runtime->parameters.data && !root.runtime->parameters.count && !root.runtime->parameters.capacity);
    CHECK(root.movie.data != stock_movie && std::string(root.movie.data) == "PAUSE_MENU_PAGES_INFO");
    CHECK(detail.depth == 2 && detail.items.count == 1 && detail.items.data[0].action == 4);
    CHECK(f.find(1).movie.data == stock_movie && f.find(1).runtime == stock_runtime);
    auto count = allocated.size();
    CHECK(!insert_tab(f.screens, ids, allocator) && allocated.size() == count);
}
void failures() {
    for (int fail = 0; fail < 6; ++fail) {
        Fixture f;
        auto before = allocated;
        auto array = f.screens.data;
        auto header = f.find(28).items.data;
        fail_after = fail;
        bool rejected = false;
        try {
            insert_tab(f.screens, ids, allocator);
        } catch (const std::bad_alloc&) { rejected = true; }
        CHECK(rejected && f.screens.data == array && f.screens.count == 4);
        CHECK(f.find(28).items.data == header && f.find(28).items.count == 3 && allocated == before);
    }
    Fixture f;
    f.find(19).id = detail_id;
    auto before = allocated;
    bool rejected = false;
    try {
        insert_tab(f.screens, ids, allocator);
    } catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected && f.screens.count == 4 && allocated == before);
}
void active_menu_rejected() {
    Fixture f;
    f.find(1).handler = reinterpret_cast<void*>(0x12340);
    auto before = allocated;
    bool rejected = false;
    try {
        insert_tab(f.screens, ids, allocator);
    } catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected && f.screens.count == 4 && allocated == before);
}
void incompatible_handler_rejected() {
    Fixture f;
    f.find(1).runtime->type = 123;
    auto before = allocated;
    bool rejected = false;
    try {
        insert_tab(f.screens, ids, allocator);
    } catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected && f.screens.count == 4 && allocated == before);
}
void presentation() {
    sandloader::ModPackage mod;
    mod.name = "Trees & <Clouds> ~r~";
    mod.version = "1.2";
    mod.author = "Renée";
    mod.types = {"graphics", "weather"};
    mod.description = "Line one\r\nLine two <img src='evil'>";
    CHECK(display_text(mod.name) == "Trees &amp; &lt;Clouds&gt; &#126;r&#126;");
    auto details = describe(mod);
    CHECK(details.size() == 6 && details[0] == display_text(mod.name));
    CHECK(details[1] == "Version: 1.2" && details[2] == "Author: Renée");
    CHECK(details[3] == "Types: graphics, weather");
    CHECK(details.back() == "Line one<br>Line two &lt;img src=&#39;evil&#39;&gt;");
    CHECK(display_text("a\nb\tc") == "a b c");
    mod.enabled = false;
    CHECK(describe(mod)[4] == "Disabled in SandLoader.ini");
    mod.valid = false;
    CHECK(describe(mod)[4] == "Invalid mod.json; see SandLoader.log");
    mod = {};
    auto empty = describe(mod);
    CHECK(empty[1] == "Version: Not specified" && empty[2] == "Author: Not specified");
    CHECK(empty.back() == "No description provided.");
    CHECK(mod.name.empty() && mod.description.empty());
    for (int i = 0; i < 3000; ++i) mod.description += "é & ~\n";
    auto long_details = describe(mod);
    std::string joined;
    for (std::size_t i = 5; i < long_details.size(); ++i) {
        const auto& line = long_details[i];
        CHECK(!line.empty() && line.size() <= 2048);
        CHECK((static_cast<unsigned char>(line.front()) & 0xc0) != 0x80);
        auto entity = line.rfind('&'), tag = line.rfind('<');
        CHECK(entity == std::string::npos || line.find(';', entity) != std::string::npos);
        CHECK(tag == std::string::npos || line.find('>', tag) != std::string::npos);
        joined += line;
    }
    CHECK(joined == display_text(mod.description, true));
}
}  // namespace
int main() {
    try {
        insertion();
        CHECK(allocated.empty());
        failures();
        CHECK(allocated.empty());
        active_menu_rejected();
        CHECK(allocated.empty());
        incompatible_handler_rejected();
        CHECK(allocated.empty());
        presentation();
        CHECK(sandloader::native_ui::sha256({}) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        std::string log;
        CHECK(!sandloader::mods_ui::start("fixture.exe", {}, sandloader::Trace([&](std::string_view s) { log += s; })));
        CHECK(log.find("unsupported executable identity") != std::string::npos);
        std::cout << "mods menu ownership, insertion and rollback passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
