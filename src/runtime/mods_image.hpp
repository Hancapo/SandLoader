#pragma once
#include "sandloader/loader.hpp"

namespace sandloader::mods_ui {
struct Preview {
    unsigned width{}, height{};
    Bytes rgba;
};
// Bounded local-file decoding; native Scaleform format 1 stores straight-alpha RGBA.
Preview read_preview(const fs::path& path);
}  // namespace sandloader::mods_ui
