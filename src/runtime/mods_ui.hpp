#pragma once
#include "sandloader/loader.hpp"
#include <functional>

namespace sandloader::mods_ui {
// enabled: saved state; restart: it differs from the running game until the next launch.
struct ToggleState {
    bool enabled = false, available = false, pending = false, restart = false;
};
// Right-hand row value; at most 13 characters ("Off (restart)").
const char* toggle_label(const ToggleState& state);
struct Actions {
    std::function<std::string(std::size_t)> status;
    std::function<void(std::size_t)> toggle;
    std::function<std::optional<ToggleState>(std::size_t)> toggle_state;
};
bool start(const fs::path& executable, const std::vector<ModPackage>& packages, const Trace& trace,
           Actions actions = {}) noexcept;
void refresh_status() noexcept;
}  // namespace sandloader::mods_ui
