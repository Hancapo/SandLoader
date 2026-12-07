#pragma once
#include "sandloader/loader.hpp"
#include "mods_ui.hpp"
#include <functional>
namespace sandloader::live_visual {
void prepare(const fs::path& executable, const fs::path& root, const fs::path& ini, const Discovery&,
             const BuildResult&, const Trace&, std::function<void()> changed = {}) noexcept;
std::string status(std::size_t index);
void request(std::size_t index);
std::optional<mods_ui::ToggleState> toggle_state(std::size_t index);
}  // namespace sandloader::live_visual
