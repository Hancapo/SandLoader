#include "mods_menu.hpp"
#include <algorithm>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace sandloader::mods_menu {
std::string display_text(std::string_view text, bool multiline) {
    std::string result;
    for (std::size_t i = 0; i < text.size(); ++i) {
        switch (text[i]) {
        case '&': result += "&amp;"; break;
        case '<': result += "&lt;"; break;
        case '>': result += "&gt;"; break;
        case '\"': result += "&quot;"; break;
        case '\'': result += "&#39;"; break;
        case '~': result += "&#126;"; break;  // Scaleform interprets tilde tokens even for raw text.
        case '\r':
            if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
            [[fallthrough]];
        case '\n': result += multiline ? "<br>" : " "; break;
        default: result += static_cast<unsigned char>(text[i]) < 32 ? ' ' : text[i]; break;
        }
    }
    return result;
}
std::vector<std::string> describe(const ModPackage& mod, std::string_view status) {
    auto field = [](std::string_view text) { return text.empty() ? std::string("Not specified") : display_text(text); };
    std::string types;
    for (const auto& type : mod.types) {
        if (!types.empty()) types += ", ";
        types += type;
    }
    std::vector<std::string> fields{display_text(mod.name),
                                    "Version: " + field(mod.version),
                                    "Author: " + field(mod.author),
                                    "Types: " + field(types),
                                    !status.empty() ? display_text(status)
                                    : !mod.valid    ? "Invalid mod.json; see SandLoader.log"
                                    : !mod.enabled  ? "Disabled in SandLoader.ini"
                                                    : "Enabled at startup",
                                    mod.description.empty() ? "No description provided."
                                                            : display_text(mod.description, true)};
    std::vector<std::string> rows;
    for (const auto& text : fields) {
        if (text.empty()) {
            rows.emplace_back();
            continue;
        }
        std::size_t start = 0, end = 0, word_end = 0;
        while (end < text.size()) {
            auto next = end + 1;
            if (text[end] == '&')
                next = text.find(';', end) + 1;
            else if (text[end] == '<')
                next = text.find('>', end) + 1;
            else
                while (next < text.size() && (static_cast<unsigned char>(text[next]) & 0xc0) == 0x80) ++next;
            // GTA's icon-text formatter has a 2176-byte buffer, including its own HTML.
            if (next - start > 2048) {
                auto split = word_end > start ? word_end : end;
                rows.push_back(text.substr(start, split - start));
                start = end = word_end = split;
            } else {
                if (text[end] == ' ' || text[end] == '<') word_end = next;
                end = next;
            }
        }
        rows.push_back(text.substr(start));
    }
    return rows;
}
namespace {
template <class T>
bool valid(const Array<T>& array) {
    return array.count <= array.capacity && (!array.count || array.data);
}
}  // namespace
bool insert_tab(Array<Screen>& screens, LayoutIds ids, Allocator allocator) {
    if (!allocator.allocate || !allocator.release || !valid(screens) || !screens.count || screens.count > 65533)
        throw std::runtime_error("invalid native menu table");
    for (const auto& screen : std::span(screens.data, screens.count))
        if (screen.handler) throw std::runtime_error("native menu handlers prevent table relocation");
    auto find = [&](std::int32_t id) -> Screen* {
        Screen* result = nullptr;
        for (auto& screen : std::span(screens.data, screens.count))
            if (screen.id == id) {
                if (result) throw std::runtime_error("duplicate native menu screen ID");
                result = &screen;
            }
        return result;
    };
    auto header = find(ids.header), source = find(ids.list_template), details = find(ids.detail_template);
    if (!header || !source || !details || header->depth != 0 || source->depth != 1 || details->depth != 2 ||
        !valid(header->items) || !header->items.count || header->items.count == 65535 || !valid(source->movie) ||
        !source->movie.count || source->movie.count == 65535 || !source->runtime ||
        source->runtime->type != info_type || source->runtime->parameters.count)
        throw std::runtime_error("native menu layout unavailable");
    auto own = find(screen_id), detail = find(detail_id);
    auto items = std::span(header->items.data, header->items.count);
    auto link = std::find_if(items.begin(), items.end(), [](const auto& item) { return item.target == screen_id; });
    if (own || detail || link != items.end()) {
        if (own && detail && link != items.end() && link->text == label_id && own->depth == 1 && detail->depth == 2 &&
            own->items.count == 1 && own->items.data && own->items.data[0].action == 4 && detail->items.count == 1 &&
            detail->items.data && detail->items.data[0].action == 4)
            return false;
        throw std::runtime_error("SandLoader menu screen ID collision");
    }
    auto settings =
        std::find_if(items.begin(), items.end(), [&](const auto& item) { return item.target == ids.settings; });
    if (settings == items.end()) throw std::runtime_error("native Settings tab unavailable");
    auto insertion = static_cast<std::size_t>(settings - items.begin()) + 1;
    // Build every owned allocation before publishing; a failed allocation changes no game state.
    auto make = [&](std::size_t bytes) {
        std::unique_ptr<void, void (*)(void*)> memory(allocator.allocate(bytes, 16), allocator.release);
        if (!memory) throw std::bad_alloc();
        std::memset(memory.get(), 0, bytes);
        return memory;
    };
    auto table = make(sizeof(Screen) * (screens.count + 2));
    auto headings = make(sizeof(Item) * (items.size() + 1));
    auto root_items = make(sizeof(Item)), detail_items = make(sizeof(Item));
    auto movie = make(source->movie.count + 1);
    auto runtime = make(sizeof(Runtime));
    *static_cast<Runtime*>(runtime.get()) = Runtime{source->runtime->type};
    std::memcpy(movie.get(), source->movie.data, source->movie.count);
    auto next_items = static_cast<Item*>(headings.get());
    std::copy_n(items.data(), insertion, next_items);
    next_items[insertion] = Item{};
    next_items[insertion].target = screen_id;
    next_items[insertion].text = label_id;
    next_items[insertion].action = 1;
    std::copy(items.begin() + insertion, items.end(), next_items + insertion + 1);
    auto next = static_cast<Screen*>(table.get());
    std::copy_n(screens.data, screens.count, next);
    auto& next_header = next[header - screens.data];
    next_header.items = {next_items, static_cast<std::uint16_t>(items.size() + 1),
                         static_cast<std::uint16_t>(items.size() + 1), 0};
    auto& root = next[screens.count];
    root = Screen{};
    root.id = screen_id;
    root.depth = 1;
    root.flags = source->flags;
    root.scroll_flags = source->scroll_flags;
    root.items = {static_cast<Item*>(root_items.get()), 1, 1, 0};
    root.items.data[0] = Item{};
    root.items.data[0].action = 4;
    // A separate INFO handler supplies native mouse/right-stick scrolling for the details column.
    root.runtime = static_cast<Runtime*>(runtime.get());
    root.movie = {static_cast<char*>(movie.get()), source->movie.count,
                  static_cast<std::uint16_t>(source->movie.count + 1), 0};
    auto& child = next[screens.count + 1];
    child = Screen{};
    child.id = detail_id;
    child.depth = 2;
    child.flags = details->flags;
    child.scroll_flags = details->scroll_flags;
    child.items = {static_cast<Item*>(detail_items.get()), 1, 1, 0};
    child.items.data[0] = Item{};
    child.items.data[0].action = 4;
    std::sort(next, next + screens.count + 2, [](const Screen& a, const Screen& b) { return a.id < b.id; });
    auto old_table = screens.data;
    auto old_headings = header->items.data;
    screens = {next, static_cast<std::uint16_t>(screens.count + 2), static_cast<std::uint16_t>(screens.count + 2), 0};
    table.release();
    headings.release();
    root_items.release();
    detail_items.release();
    movie.release();
    runtime.release();
    // Existing records were relocated, not destroyed; their allocations still belong to the game.
    allocator.release(old_headings);
    allocator.release(old_table);
    return true;
}
}  // namespace sandloader::mods_menu
