#pragma once
#include <cstdint>
#include <functional>
#include <memory>

namespace sandloader::native_clouds {
void initialize(std::uint8_t* verified_image);
// Keep the native manager alive throughout suspension. Call at the render-done
// boundary, then wait for ready(); the cloud hat name/order must stay stable.
void pause();
// Only covers calls through the cloud manager; streaming/render retirement is separate.
bool ready();
// Restore the drained baseline under the gate, then replay queued script/weather
// actions in order. If restore throws, the gate and pending actions stay in place.
// Establishes the main viewport when render-done has popped the camera context.
void resume(const std::function<void()>& restore);
// Construct/release at a render-done boundary after ready(). Keep catalog and
// resource pools stable until deferred references have retired before remounting.
class LayerSuspension {
    struct Impl;
    std::unique_ptr<Impl> impl_;

public:
    LayerSuspension();
    ~LayerSuspension();
    // False means the native retirement queue is full; nothing was changed.
    // A later request-clear error can be retried without transferring refs twice.
    bool release();
    // Call inside resume's callback after publishing or rolling back settings.
    void restore();
};
}  // namespace sandloader::native_clouds
