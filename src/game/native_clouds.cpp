#include "native_clouds.hpp"
#include "core/native_ui.hpp"
#include "native_cloud_layout.hpp"
#include "native_streaming.hpp"
#include <MinHook.h>
#include <array>
#include <cmath>
#include <deque>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace sandloader::native_clouds {
namespace {
enum class Kind { update, weather, script, preload, load_name, unload_name, unload_all, flush };
struct Command {
    Kind kind;
    int index = 0;
    float seconds = 0;
    bool flag = false;
    std::array<char, 64> name{};
};
class CloudCommands {
    void* manager_;
    std::function<void(void*, const Command&)> invoke_;
    std::mutex mutex_;
    std::deque<Command> pending_;
    unsigned active_ = 0;
    bool paused_ = false, resuming_ = false;
    static thread_local CloudCommands* executing_;

public:
    class Call {
        CloudCommands *owner_ = nullptr, *previous_ = nullptr;
        bool admitted_ = false, counted_ = false;

    public:
        explicit Call(bool admitted) : admitted_(admitted) {}
        Call(CloudCommands* owner, bool counted)
            : owner_(owner), previous_(executing_), admitted_(true), counted_(counted) {
            executing_ = owner;
        }
        Call(const Call&) = delete;
        Call& operator=(const Call&) = delete;
        Call(Call&& other) noexcept
            : owner_(std::exchange(other.owner_, nullptr)),
              previous_(other.previous_),
              admitted_(other.admitted_),
              counted_(other.counted_) {}
        explicit operator bool() const { return admitted_; }
        ~Call() {
            if (!owner_) return;
            executing_ = previous_;
            if (counted_) {
                std::lock_guard lock(owner_->mutex_);
                --owner_->active_;
            }
        }
    };
    CloudCommands(void* manager, std::function<void(void*, const Command&)> invoke)
        : manager_(manager), invoke_(std::move(invoke)) {}
    bool owns(void* manager) const { return manager_ == manager; }
    Call enter(void* manager, Command command, const char* name = nullptr) {
        if (manager != manager_ || executing_ == this) return Call(true);
        std::lock_guard lock(mutex_);
        if (!paused_) {
            ++active_;
            return Call(this, true);
        }
        if (command.kind == Kind::update) return Call(false);
        if (command.kind == Kind::preload || command.kind == Kind::load_name || command.kind == Kind::unload_name) {
            if (!name) return Call(false);
            std::size_t i = 0;
            for (; i < command.name.size() && name[i]; ++i) command.name[i] = name[i];
            // Native hat names have 64 bytes; truncation could select a different hat.
            if (i == command.name.size()) return Call(false);
        }
        pending_.push_back(command);
        return Call(false);
    }
    void pause() {
        std::lock_guard lock(mutex_);
        if (paused_) throw std::runtime_error("cloud commands are already suspended");
        paused_ = true;
    }
    bool ready() {
        std::lock_guard lock(mutex_);
        return paused_ && !resuming_ && !active_;
    }
    bool restoring_here() {
        std::lock_guard lock(mutex_);
        return resuming_ && executing_ == this;
    }
    void resume(const std::function<void()>& restore) {
        {
            std::lock_guard lock(mutex_);
            if (!paused_ || resuming_ || active_) throw std::runtime_error("cloud commands are not ready to resume");
            resuming_ = true;
        }
        Call bypass(this, false);
        try {
            restore();
            for (;;) {
                Command command;
                {
                    std::lock_guard lock(mutex_);
                    if (pending_.empty()) {
                        paused_ = false;
                        resuming_ = false;
                        return;
                    }
                    command = pending_.front();
                }
                invoke_(manager_, command);
                std::lock_guard lock(mutex_);
                pending_.pop_front();
            }
        } catch (...) {
            std::lock_guard lock(mutex_);
            resuming_ = false;
            throw;
        }
    }
};
thread_local CloudCommands* CloudCommands::executing_ = nullptr;

void resume_in_viewport(CloudCommands& gate, std::uint8_t* manager, void (*push)(void*, void*), void (*pop)(void*),
                        const std::function<void()>& restore) {
    auto depth = *reinterpret_cast<int*>(manager + 0xabc);
    if (depth < 0 || depth > 3) throw std::runtime_error("invalid cloud viewport stack depth");
    auto viewport = *reinterpret_cast<void**>(manager + (depth ? 0xab8 + 8 * depth : 0xaa0));
    float altitude = 0;
    SIZE_T copied = 0;
    if (!viewport ||
        !ReadProcessMemory(GetCurrentProcess(),
                           reinterpret_cast<const void*>(reinterpret_cast<std::uintptr_t>(viewport) + 0x108), &altitude,
                           sizeof(altitude), &copied) ||
        copied != sizeof(altitude) || !std::isfinite(altitude))
        throw std::runtime_error("cloud resume camera is unavailable");
    // Render-done has an empty viewport stack; native altitude-triggered layers require a camera context.
    if (!depth) push(manager, viewport);
    struct Pop {
        void* manager;
        void (*pop)(void*);
        ~Pop() {
            if (pop) pop(manager);
        }
    } scope{manager, depth ? nullptr : pop};
    gate.resume(restore);
}

struct RetirementReference {
    void* module;
    unsigned index, padding = 0;
};
static_assert(sizeof(RetirementReference) == 16 && sizeof(NativeArray<RetirementReference>) == 16);
struct LayerCallbacks {
    std::function<int(unsigned)> lookup;
    std::function<StreamingState(unsigned)> inspect;
    std::function<void(unsigned)> clear;
    std::function<void(void*)> lock, unlock, preload;
    std::function<void(void*, float, float, bool)> start;
};
std::array<std::uint8_t, 5> hat_flags(const CloudHatBytes& hat) {
    return {hat[153], hat[154], hat[155], hat[160], hat[161]};
}
std::array<std::uint8_t, 7> layer_flags(const CloudLayerBytes& layer) {
    return {layer[56], layer[57], layer[58], layer[76], layer[77], layer[120], layer[121]};
}
class CloudLayers {
    struct SavedLayer {
        CloudLayerBytes* pointer;
        unsigned name;
        int slot;
        std::array<std::uint8_t, 7> flags;
        int resolved = -1;
    };
    struct SavedHat {
        CloudHatBytes* pointer;
        std::string name;
        std::array<std::uint8_t, 5> flags;
        std::vector<SavedLayer> layers;
        bool preloaded = false;
    };
    struct Resource {
        unsigned global, local, references = 0;
    };
    std::uint8_t *manager_, *drawlist_;
    void* module_;
    LayerCallbacks functions_;
    std::vector<SavedHat> hats_;
    std::map<unsigned, Resource> resources_;
    std::vector<RetirementReference> references_;
    int weather_, script_, selected_ = -1;
    bool released_ = false, requests_cleared_ = false, restored_ = false;
    void clear_requests() {
        if (requests_cleared_) return;
        for (const auto& [local, resource] : resources_) functions_.clear(resource.global);
        requests_cleared_ = true;
    }
    void check_catalog() const {
        auto hats = cloud_hats(manager_);
        if (hats.size() != hats_.size() || *reinterpret_cast<int*>(manager_ + 1856) != weather_ ||
            *reinterpret_cast<int*>(manager_ + 1860) != script_)
            throw std::runtime_error("native cloud selection or catalog changed during suspension");
        for (std::size_t i = 0; i < hats.size(); ++i)
            if (cloud_hat_name(hats[i]) != hats_[i].name)
                throw std::runtime_error("native cloud hat identities changed");
    }
    void check_original() const {
        check_catalog();
        auto hats = cloud_hats(manager_);
        for (std::size_t i = 0; i < hats.size(); ++i) {
            const auto& saved = hats_[i];
            auto layers = cloud_layers(hats[i]);
            if (&hats[i] != saved.pointer || hat_flags(hats[i]) != saved.flags || layers.size() != saved.layers.size())
                throw std::runtime_error("native cloud hats changed before release");
            for (std::size_t j = 0; j < layers.size(); ++j) {
                const auto& old = saved.layers[j];
                if (&layers[j] != old.pointer || layer_flags(layers[j]) != old.flags ||
                    *reinterpret_cast<const unsigned*>(layers[j].data() + 8) != old.name ||
                    *reinterpret_cast<const int*>(layers[j].data() + 60) != old.slot)
                    throw std::runtime_error("native cloud layer changed before release");
                if ((layers[j][56] || layers[j][57]) && functions_.lookup(old.name) != old.resolved)
                    throw std::runtime_error("native cloud drawable mapping changed before release");
            }
        }
    }

public:
    CloudLayers(void* manager, void* drawlist, void* module, unsigned first, LayerCallbacks functions)
        : manager_(static_cast<std::uint8_t*>(manager)),
          drawlist_(static_cast<std::uint8_t*>(drawlist)),
          module_(module),
          functions_(std::move(functions)) {
        if (!manager || !drawlist || !module || !functions_.lookup || !functions_.inspect || !functions_.clear ||
            !functions_.lock || !functions_.unlock || !functions_.preload || !functions_.start)
            throw std::runtime_error("cloud layer release is not initialized");
        weather_ = *reinterpret_cast<int*>(manager_ + 1856);
        script_ = *reinterpret_cast<int*>(manager_ + 1860);
        auto hats = cloud_hats(manager_);
        for (const auto& hat : hats) {
            SavedHat saved{const_cast<CloudHatBytes*>(&hat), cloud_hat_name(hat), hat_flags(hat)};
            for (auto flag : saved.flags)
                if (flag > 1) throw std::runtime_error("invalid cloud hat lifecycle flag");
            for (const auto& layer : cloud_layers(hat)) {
                auto flags = layer_flags(layer);
                for (auto flag : flags)
                    if (flag > 1) throw std::runtime_error("invalid cloud layer lifecycle flag");
                auto name = *reinterpret_cast<const unsigned*>(layer.data() + 8);
                auto slot = *reinterpret_cast<const int*>(layer.data() + 60);
                if (slot < -1 || (layer[58] && (!layer[56] || slot < 0)) || (layer[56] && slot < 0))
                    throw std::runtime_error("inconsistent cloud layer ownership");
                saved.layers.push_back({const_cast<CloudLayerBytes*>(&layer), name, slot, flags});
                saved.preloaded |= layer[57] != 0;
                if (layer[56] || layer[57]) {
                    auto local = functions_.lookup(name);
                    saved.layers.back().resolved = local;
                    if (local < -1 || (slot >= 0 && slot != local))
                        throw std::runtime_error("cloud drawable registration changed");
                    if (local < 0) continue;
                    if (first > UINT32_MAX - static_cast<unsigned>(local))
                        throw std::runtime_error("cloud streaming index overflow");
                    auto global = first + local;
                    auto& resource =
                        resources_.try_emplace(local, Resource{global, static_cast<unsigned>(local)}).first->second;
                    if (layer[58]) {
                        ++resource.references;
                        references_.push_back({module_, resource.local});
                    }
                }
            }
            hats_.push_back(std::move(saved));
        }
        if (references_.size() > UINT16_MAX)
            throw std::runtime_error("cloud references exceed native retirement queue size");
        auto valid = [&](int index) { return index >= 0 && static_cast<std::size_t>(index) < hats.size(); };
        auto selected = valid(script_) ? script_ : weather_;
        if (valid(selected)) {
            const auto& hat = hats[selected];
            // UnloadAll/Flush(out) retain desired indices; don't resurrect a hidden hat.
            if ((hat[153] || (hat[160] && hat[161])) && !(hat[160] && !hat[161])) selected_ = selected;
        }
    }
    bool release() {
        if (restored_) throw std::runtime_error("cloud layers have already resumed");
        if (released_) {
            clear_requests();
            return true;
        }
        check_original();
        for (const auto& [local, resource] : resources_) {
            auto state = functions_.inspect(resource.global);
            if (state.references < 0 || static_cast<unsigned>(state.references) < resource.references ||
                (resource.references && !state.resident))
                throw std::runtime_error("cloud drawable references changed before release");
        }
        {
            auto critical = drawlist_ + 84656;
            functions_.lock(critical);
            struct Unlock {
                LayerCallbacks& functions;
                void* critical;
                ~Unlock() { functions.unlock(critical); }
            } unlock{functions_, critical};
            auto buffer = *reinterpret_cast<unsigned*>(drawlist_ + 172);
            if (buffer >= 4) throw std::runtime_error("invalid native retirement buffer");
            auto& queue = *reinterpret_cast<NativeArray<RetirementReference>*>(drawlist_ + 1488 + 16 * buffer);
            queue.values(UINT16_MAX);
            if (queue.capacity && !queue.data) throw std::runtime_error("native retirement queue has no storage");
            if (references_.size() > queue.capacity - queue.count) return false;
            for (const auto& reference : references_) queue.data[queue.count++] = reference;
            for (auto& hat : hats_) {
                auto& bytes = *hat.pointer;
                bytes[153] = bytes[154] = bytes[155] = bytes[160] = bytes[161] = 0;
                for (auto& saved : hat.layers) {
                    auto& layer = *saved.pointer;
                    layer[56] = layer[57] = layer[58] = layer[76] = layer[77] = layer[120] = layer[121] = 0;
                    *reinterpret_cast<int*>(layer.data() + 60) = -1;
                    *reinterpret_cast<int*>(layer.data() + 124) = -1;
                    *reinterpret_cast<int*>(layer.data() + 128) = -1;
                }
            }
            released_ = true;
        }
        // ClearRequiredFlag can cancel IO; hide consumers and transfer held refs first.
        clear_requests();
        return true;
    }
    void restore() {
        if (!released_ || restored_) return;
        check_catalog();
        if (!cloud_hats_idle(manager_)) throw std::runtime_error("cloud consumers became active during suspension");
        auto hats = cloud_hats(manager_);
        for (std::size_t i = 0; i < hats.size(); ++i)
            if (hats_[i].preloaded) functions_.preload(const_cast<std::uint8_t*>(hats[i].data()));
        // shortcut: finish the current fade immediately; preserve its phase if smooth reload transitions are needed.
        if (selected_ >= 0) functions_.start(const_cast<std::uint8_t*>(hats[selected_].data()), 0.f, 0.f, false);
        restored_ = true;
    }
};

void (*original_update)(void*, bool) = nullptr;
void (*original_weather)(void*, int, float, bool) = nullptr;
void (*original_script)(void*, int, float) = nullptr;
void (*original_preload)(void*, const char*) = nullptr;
void (*original_load_name)(void*, const char*, float) = nullptr;
void (*original_unload_name)(void*, const char*, float) = nullptr;
void (*original_unload_all)(void*) = nullptr;
void (*original_flush)(void*, bool) = nullptr;
std::unique_ptr<CloudCommands> commands;
std::mutex installation_mutex;
std::uint8_t* installed_image = nullptr;
bool installation_complete = false;
void invoke(void* manager, const Command& command) {
    switch (command.kind) {
    case Kind::update: original_update(manager, command.flag); break;
    case Kind::weather: original_weather(manager, command.index, command.seconds, command.flag); break;
    case Kind::script: original_script(manager, command.index, command.seconds); break;
    case Kind::preload: original_preload(manager, command.name.data()); break;
    case Kind::load_name: original_load_name(manager, command.name.data(), command.seconds); break;
    case Kind::unload_name: original_unload_name(manager, command.name.data(), command.seconds); break;
    case Kind::unload_all: original_unload_all(manager); break;
    case Kind::flush: original_flush(manager, command.flag); break;
    }
}
void update_hook(void* manager, bool skip_weather) {
    if (auto call = commands->enter(manager, {Kind::update, 0, 0, skip_weather}))
        original_update(manager, skip_weather);
}
void weather_hook(void* manager, int index, float seconds, bool assumed) {
    if (auto call = commands->enter(manager, {Kind::weather, index, seconds, assumed}))
        original_weather(manager, index, seconds, assumed);
}
void script_hook(void* manager, int index, float seconds) {
    if (auto call = commands->enter(manager, {Kind::script, index, seconds})) original_script(manager, index, seconds);
}
void preload_hook(void* manager, const char* name) {
    if (auto call = commands->enter(manager, {Kind::preload}, name)) original_preload(manager, name);
}
void load_name_hook(void* manager, const char* name, float seconds) {
    if (auto call = commands->enter(manager, {Kind::load_name, 0, seconds}, name))
        original_load_name(manager, name, seconds);
}
void unload_name_hook(void* manager, const char* name, float seconds) {
    if (auto call = commands->enter(manager, {Kind::unload_name, 0, seconds}, name))
        original_unload_name(manager, name, seconds);
}
void unload_all_hook(void* manager) {
    if (auto call = commands->enter(manager, {Kind::unload_all})) original_unload_all(manager);
}
void flush_hook(void* manager, bool out) {
    if (auto call = commands->enter(manager, {Kind::flush, 0, 0, out})) original_flush(manager, out);
}
CloudCommands& controller() {
    std::lock_guard lock(installation_mutex);
    if (!installation_complete) throw std::runtime_error("cloud command hooks are unavailable");
    if (!commands->owns(*reinterpret_cast<void**>(installed_image + 0x42d5a48)))
        throw std::runtime_error("native cloud manager changed after hook installation");
    return *commands;
}
}  // namespace
void initialize(std::uint8_t* image) {
    std::lock_guard lock(installation_mutex);
    if (installed_image) {
        if (installed_image != image || !installation_complete)
            throw std::runtime_error("cloud hook installation is incomplete or belongs to another image");
        if (!commands->owns(*reinterpret_cast<void**>(image + 0x42d5a48)))
            throw std::runtime_error("native cloud manager was replaced");
        return;
    }
    if (!image) throw std::runtime_error("missing verified game image");
    struct Guard {
        std::size_t rva, size;
        const char* sha;
    };
    for (const auto& guard :
         std::array{Guard{0x275910, 22, "1a2aa4fca5d9d9a0011624e53a561bbe5accd5f40b6824305b2ebdb91408f8be"},
                    Guard{0x275930, 30, "e4058e4a906bf647218d5690ef8a2ac5d3ba3da96248df1d9b04b5a5899bad3a"},
                    Guard{0xb281f0, 295, "db07ebaa306b9bb93e4623179a03e8219fbbe541822b92bb8263b03ad5c65914"},
                    Guard{0xb2bed0, 672, "c019b8976e8a70987b9861a473732172015f92397eaef6a193c6338d8a0c181d"},
                    Guard{0xb2c2d0, 625, "c023dffb02a2854b369516e9072456e97bf192b7631aec40278f86beac7b8341"},
                    Guard{0xb2c550, 124, "7d41759a02d82924b1ce881a0cb6ff70c3e0d7a7d047392ee93785a5bf6fa4c1"},
                    Guard{0xb2c5d0, 130, "7323b6fd45515a39dc281680f444faa3dfb88191012356277e1e6c3c25b6eb36"},
                    Guard{0xb2c660, 147, "40f850a5cbdf40ce3c0eaf3a3ffa93e9a56be40b526140e926b4342ca98098b0"},
                    Guard{0xb2c700, 121, "9e784c725290c21d186e58a4419b9b3f8901c52d31baf507066fc45c8ed13012"},
                    Guard{0xb2c780, 440, "01c998e41070984ef13ed91e87798f12f7cc1fd8f29fc3acaad2076dfec13b94"}})
        if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
            throw std::runtime_error("unsupported native cloud command function");
    auto manager = *reinterpret_cast<void**>(image + 0x42d5a48);
    if (!manager) throw std::runtime_error("native cloud manager is not initialized");
    auto status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED)
        throw std::runtime_error("cloud hooks could not initialize");
    struct Hook {
        std::size_t rva;
        void* replacement;
        void** original;
    };
    const std::array hooks{
        Hook{0xb281f0, reinterpret_cast<void*>(&update_hook), reinterpret_cast<void**>(&original_update)},
        Hook{0xb2bed0, reinterpret_cast<void*>(&weather_hook), reinterpret_cast<void**>(&original_weather)},
        Hook{0xb2c2d0, reinterpret_cast<void*>(&script_hook), reinterpret_cast<void**>(&original_script)},
        Hook{0xb2c550, reinterpret_cast<void*>(&preload_hook), reinterpret_cast<void**>(&original_preload)},
        Hook{0xb2c5d0, reinterpret_cast<void*>(&load_name_hook), reinterpret_cast<void**>(&original_load_name)},
        Hook{0xb2c660, reinterpret_cast<void*>(&unload_name_hook), reinterpret_cast<void**>(&original_unload_name)},
        Hook{0xb2c700, reinterpret_cast<void*>(&unload_all_hook), reinterpret_cast<void**>(&original_unload_all)},
        Hook{0xb2c780, reinterpret_cast<void*>(&flush_hook), reinterpret_cast<void**>(&original_flush)}};
    std::size_t created = 0;
    try {
        commands = std::make_unique<CloudCommands>(manager, &invoke);
        for (const auto& hook : hooks) {
            if (MH_CreateHook(image + hook.rva, hook.replacement, hook.original) != MH_OK)
                throw std::runtime_error("cloud command hook unavailable");
            ++created;
        }
        for (const auto& hook : hooks)
            if (MH_QueueEnableHook(image + hook.rva) != MH_OK)
                throw std::runtime_error("cloud hook could not be queued");
    } catch (...) {
        for (std::size_t i = 0; i < created; ++i) MH_RemoveHook(image + hooks[i].rva);
        commands.reset();
        throw;
    }
    // Apply can fail after enabling some hooks; keep their forwarding state alive.
    installed_image = image;
    if (MH_ApplyQueued() != MH_OK) throw std::runtime_error("cloud hooks could not all be enabled");
    installation_complete = true;
}
void pause() { controller().pause(); }
bool ready() { return controller().ready(); }
void resume(const std::function<void()>& restore) {
    auto& gate = controller();
    resume_in_viewport(gate, installed_image + 0x2e977e0,
                       reinterpret_cast<void (*)(void*, void*)>(installed_image + 0x275910),
                       reinterpret_cast<void (*)(void*)>(installed_image + 0x275930), restore);
}

struct LayerSuspension::Impl {
    std::uint8_t *image, *manager, *drawlist;
    NativeStreaming streaming;
    CloudLayers layers;
    explicit Impl(std::uint8_t* base)
        : image(base),
          manager(*reinterpret_cast<std::uint8_t**>(base + 0x42d5a48)),
          drawlist(*reinterpret_cast<std::uint8_t**>(base + 0x475b750)),
          streaming(base),
          layers(manager, drawlist, base + 0x3ed6268, *reinterpret_cast<unsigned*>(base + 0x3ed6270),
                 LayerCallbacks{[base](unsigned name) {
                                    return reinterpret_cast<int (*)(const unsigned*)>(base + 0xbc3c70)(&name);
                                },
                                [this](unsigned index) { return streaming.inspect_drawable(index); },
                                [this](unsigned index) { streaming.clear_cloud_request(index); },
                                reinterpret_cast<void (*)(void*)>(base + 0x1388f0),
                                reinterpret_cast<void (*)(void*)>(base + 0x138920),
                                reinterpret_cast<void (*)(void*)>(base + 0xb2a620),
                                reinterpret_cast<void (*)(void*, float, float, bool)>(base + 0xb2a9d0)}) {}
    void check_managers() const {
        if (*reinterpret_cast<std::uint8_t**>(image + 0x42d5a48) != manager ||
            *reinterpret_cast<std::uint8_t**>(image + 0x475b750) != drawlist)
            throw std::runtime_error("cloud or render manager changed during suspension");
    }
};
LayerSuspension::LayerSuspension() {
    if (!controller().ready()) throw std::runtime_error("cloud command calls have not drained");
    auto image = installed_image;
    struct Guard {
        std::size_t rva, size;
        const char* sha;
    };
    for (const auto& guard :
         std::array{Guard{0xb2a620, 211, "60b8b03fa51497636c6888cfe251f201be0d23a78ed5a23a16f54da395380cd2"},
                    Guard{0xb2a9d0, 301, "dc8b8d800477fbc0db67183683991cd6fab683965606f93ed3cc1269039d34c8"},
                    Guard{0xb2a700, 274, "5b6dc36730a82b3b9b10d4d35303a5d91122927dc124b5f90c7770c45cf2c2e2"},
                    Guard{0xbc3c70, 60, "4b235519438881adfbad0794d6e07ed62191577685c97159f28bf816c4a5e984"},
                    Guard{0x1402fd0, 786, "cb0d6a2a0e4ea2f7338b6a00d2d7cc636183d780756affe252dd9aa6e284f73b"},
                    Guard{0x1402f80, 35, "dac8b44b63b30e266769b97b16edab19a88561a70b49f4f0fb613757e2511e0d"},
                    Guard{0x1388f0, 14, "e3b40d5d969e7632142454ccee1e0bb3c8bc529a19475beff0183b5d47d29af4"},
                    Guard{0x138920, 14, "c572addf33ff7aa58dc9f7db881040a6ff8a32a80f03c8aeea9fc40bf36e25e7"}})
        if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
            throw std::runtime_error("unsupported native cloud release function");
    auto manager = *reinterpret_cast<std::uint8_t**>(image + 0x42d5a48);
    if (*reinterpret_cast<std::uint8_t**>(image + 0x3ed6268) != image + 0x2611d80 ||
        *reinterpret_cast<void**>(manager + 1872) ||
        *reinterpret_cast<std::uint8_t**>(manager + 1880) != image + 0xbc3c70)
        throw std::runtime_error("unsupported cloud drawable resolver");
    impl_ = std::make_unique<Impl>(image);
}
LayerSuspension::~LayerSuspension() = default;
bool LayerSuspension::release() {
    if (!controller().ready()) throw std::runtime_error("cloud command gate is not suspended");
    impl_->check_managers();
    return impl_->layers.release();
}
void LayerSuspension::restore() {
    if (!controller().restoring_here()) throw std::runtime_error("cloud layers must restore inside the command gate");
    impl_->check_managers();
    impl_->layers.restore();
}
}  // namespace sandloader::native_clouds
