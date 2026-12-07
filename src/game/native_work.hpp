#pragma once
#include <cstdint>
#include <functional>

namespace sandloader::native_work {
void initialize(std::uint8_t* verified_image);
// Only call from the verified render-done callback on the game thread. The lease
// lasts for this invocation; never retain it while awaiting streaming completion.
bool run_if_idle(const std::function<void()>& operation);
}  // namespace sandloader::native_work
