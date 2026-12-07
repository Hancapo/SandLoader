#pragma once
#include "runtime/mods_ui.hpp"
#include "sandloader/package_state.hpp"
#include <memory>

namespace sandloader {
// Process-lifetime owner; an in-flight native transaction must survive recovery retries.
class NativePackageRuntime {
    struct Impl;
    std::unique_ptr<Impl> impl_;

public:
    NativePackageRuntime(std::uint8_t* image, const fs::path& root, const fs::path& ini, const Discovery&,
                         const BuildResult&, const Trace&, std::function<void(const Bytes&)> apply_visual);
    ~NativePackageRuntime();
    // Invoked after the native render-done callback; never while holding a UI lock.
    bool tick();
    void request(std::size_t index);
    std::string status(std::size_t index) const;
    std::optional<mods_ui::ToggleState> toggle_state(std::size_t index) const;
    // The file the running generation serves for a logical path ("commoncrc:/data/...") in the order GTA's live
    // mounts resolve it; game thread (takes the native mount lock). nullopt when no mount holds it.
    std::optional<PackageFile> mounted(std::string_view logical);
    // GTA's visualsettings.dat table could not be validated (reason): mods that change that file become restart-only.
    void refuse_visual(std::string reason);
};
}  // namespace sandloader
