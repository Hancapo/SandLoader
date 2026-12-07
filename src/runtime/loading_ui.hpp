#pragma once
#include "sandloader/loader.hpp"

namespace sandloader::loading_ui {
// requested is the [Experimental] LoadingScreenProgress setting.
bool start(const fs::path& executable, bool requested, const Trace&) noexcept;
void update(std::string_view) noexcept;
void patch_read(std::string_view) noexcept;
void finish() noexcept;
}  // namespace sandloader::loading_ui
