#pragma once
#include "sandloader/loader.hpp"
#include <cstddef>

namespace sandloader::mods_menu {
// Enhanced .16 menu records; these own game-allocated arrays and strings.
template <class T>
struct Array {
    T* data{};
    std::uint16_t count{}, capacity{};
    std::uint32_t padding{};
};
struct Item {
    std::int32_t target{-1};
    std::uint32_t text{};
    std::uint64_t reserved{};
    Array<std::uint32_t> contexts;
    std::uint8_t preference{}, option{}, action{}, state{}, flags{};
    std::uint8_t padding[3]{};
};
struct Runtime {
    std::uint32_t type{}, padding{};
    std::uint64_t sorted{1};
    Array<void> parameters;
};
static_assert(sizeof(Runtime) == 32 && offsetof(Runtime, parameters) == 16);
struct Screen {
    void* handler{};
    Array<Item> items;
    void* buttons{};
    void* context_menu{};
    Runtime* runtime{};
    Array<char> movie;
    std::int32_t id{-1}, depth{};
    std::uint16_t flags{}, scroll_flags{};
    std::uint32_t padding{};
};
static_assert(sizeof(Item) == 40 && offsetof(Item, action) == 34);
static_assert(sizeof(Screen) == 80 && offsetof(Screen, movie) == 48 && offsetof(Screen, id) == 64);
inline constexpr std::int32_t screen_id = 0x534c0001, detail_id = 0x534c0002;
inline constexpr std::uint32_t label_id = 0x534c0003;
inline constexpr std::uint32_t info_type = 0x680db0b0;
struct LayoutIds {
    std::int32_t header, settings, list_template, detail_template;
};
struct Allocator {
    void* (*allocate)(std::size_t, std::size_t);
    void (*release)(void*);
};
// Returns false when this exact extension is already present. Failures leave the menu unchanged.
bool insert_tab(Array<Screen>& screens, LayoutIds ids, Allocator allocator);
std::string display_text(std::string_view text, bool multiline = false);
std::vector<std::string> describe(const ModPackage& mod, std::string_view status = {});
}  // namespace sandloader::mods_menu
