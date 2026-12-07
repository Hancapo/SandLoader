#include "native_work.hpp"
#include "core/native_ui.hpp"
#include <MinHook.h>
#include <array>
#include <condition_variable>
#include <memory>
#include <mutex>

namespace sandloader::native_work {
namespace {
class WorkGate {
    std::mutex mutex_;
    std::condition_variable wake_;
    unsigned active_ = 0;
    bool held_ = false;
    static thread_local WorkGate* executing_;

public:
    class Call {
        WorkGate *owner_, *previous_;

    public:
        explicit Call(WorkGate* owner) : owner_(owner), previous_(executing_) {
            if (owner_) executing_ = owner_;
        }
        Call(const Call&) = delete;
        ~Call() {
            if (!owner_) return;
            executing_ = previous_;
            std::lock_guard lock(owner_->mutex_);
            --owner_->active_;
        }
    };
    class Hold {
        friend class WorkGate;
        WorkGate *owner_ = nullptr, *previous_ = nullptr;

    public:
        ~Hold() {
            if (!owner_) return;
            executing_ = previous_;
            {
                std::lock_guard lock(owner_->mutex_);
                owner_->held_ = false;
            }
            owner_->wake_.notify_all();
        }
    };
    Call enter() {
        if (executing_ == this) return Call(nullptr);
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [this] { return !held_; });
        ++active_;
        return Call(this);
    }
    std::unique_ptr<Hold> try_hold() {
        auto hold = std::make_unique<Hold>();
        std::lock_guard lock(mutex_);
        if (held_ || active_) return {};
        hold->owner_ = this;
        hold->previous_ = executing_;
        held_ = true;
        executing_ = this;
        return hold;
    }
};
thread_local WorkGate* WorkGate::executing_ = nullptr;
WorkGate gate;
std::uint8_t* image = nullptr;
bool ready = false;
std::once_flag installation;
using Loader = std::uintptr_t (*)(void*);
Loader load_original = nullptr, finish_original = nullptr;
void (*deferred_original)(void*) = nullptr;
std::uintptr_t (*request_original)(void*, unsigned, unsigned) = nullptr;
std::uintptr_t (*remove_original)(void*, unsigned) = nullptr;
bool (*xml_original)(void*, const char*, const char*, void*, void*, void*, std::uint8_t, std::uint8_t, void*) = nullptr;
std::uintptr_t load_hook(void* self) {
    auto call = gate.enter();
    return load_original(self);
}
std::uintptr_t finish_hook(void* self) {
    auto call = gate.enter();
    return finish_original(self);
}
void deferred_hook(void* self) {
    auto call = gate.enter();
    deferred_original(self);
}
std::uintptr_t request_hook(void* self, unsigned index, unsigned flags) {
    auto call = gate.enter();
    return request_original(self, index, flags);
}
std::uintptr_t remove_hook(void* self, unsigned index) {
    auto call = gate.enter();
    return remove_original(self, index);
}
bool xml_hook(void* self, const char* path, const char* extension, void* descriptor, void* object, void* callback,
              std::uint8_t destroy, std::uint8_t option, void* options) {
    auto call = gate.enter();
    return xml_original(self, path, extension, descriptor, object, callback, destroy, option, options);
}
struct Guard {
    std::size_t rva, size;
    const char* digest;
};
constexpr Guard guards[]{{0xcef6b0, 640, "ddad595c0d07c5c684c51958763abd2eaea2387fbf2adb0ae2eafcbd57cdc87b"},
                         {0xceff20, 987, "d49a79282c1f709e98eac1752b579f9ecdc89abe0b63161f011f8c98e4e36fe1"},
                         {0xceed20, 242, "1abf230cf45334b4d994f2a9a9dc9abd77b5bff52cce323fef48ff8a7d7a85d4"},
                         {0xce5270, 1586, "b6d06388c9bcd07f337d9849293f8d3c0165beea201311b38bb818bb5dc90c55"},
                         {0xce4cd0, 1315, "1d6f12f657cfdd1b7a9790ab3c0359cc93deadf0b6e55a07029677ad4a03c715"},
                         {0xac6b30, 1213, "476f0b43eedd9189fe7b9d731ff75cefa32cb66381341a092ec8c43c87f883c1"}};
void* replacements[]{reinterpret_cast<void*>(&load_hook),     reinterpret_cast<void*>(&finish_hook),
                     reinterpret_cast<void*>(&deferred_hook), reinterpret_cast<void*>(&request_hook),
                     reinterpret_cast<void*>(&remove_hook),   reinterpret_cast<void*>(&xml_hook)};
template <class T>
T read(const void* address) {
    T value{};
    SIZE_T copied = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), address, &value, sizeof(value), &copied) || copied != sizeof(value))
        throw std::runtime_error("native work state is unreadable");
    return value;
}
bool idle() {
    auto loader = image + 0x42fa028;
    if (read<std::uint32_t>(loader + 8) || read<std::uint32_t>(loader + 199456) ||
        read<std::uint32_t>(loader + 199720) || read<std::uint16_t>(loader + 199792) ||
        read<std::uint8_t>(image + 0x432aca0))
        return false;
    auto worker = read<const std::uint8_t*>(loader + 199776);
    if (worker && read<std::uint32_t>(worker + 99632)) return false;
    auto xml = read<const std::uint8_t*>(image + 0x4152170);
    return xml && read<std::int32_t>(xml + 176) == 0;
}
}  // namespace
void initialize(std::uint8_t* verified_image) {
    if (!verified_image) throw std::runtime_error("native work hooks require a verified game image");
    std::call_once(installation, [&] {
        image = verified_image;
        std::array<Bytes, std::size(guards)> originals;
        for (std::size_t i = 0; i < std::size(guards); ++i) {
            const auto& g = guards[i];
            auto& bytes = originals[i];
            bytes.resize(g.size);
            SIZE_T copied = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), image + g.rva, bytes.data(), bytes.size(), &copied) ||
                copied != bytes.size() || native_ui::sha256(bytes) != g.digest)
                throw std::runtime_error("unsupported native work function");
        }
        auto result = MH_Initialize();
        if (result != MH_OK && result != MH_ERROR_ALREADY_INITIALIZED)
            throw std::runtime_error("native work hook initialization failed");
        void** trampolines[]{reinterpret_cast<void**>(&load_original),     reinterpret_cast<void**>(&finish_original),
                             reinterpret_cast<void**>(&deferred_original), reinterpret_cast<void**>(&request_original),
                             reinterpret_cast<void**>(&remove_original),   reinterpret_cast<void**>(&xml_original)};
        std::size_t created = 0;
        try {
            for (; created < std::size(guards); ++created)
                if (MH_CreateHook(image + guards[created].rva, replacements[created], trampolines[created]) != MH_OK)
                    throw std::runtime_error("native work hook creation failed");
            for (const auto& g : guards)
                if (MH_QueueEnableHook(image + g.rva) != MH_OK)
                    throw std::runtime_error("native work hook queue failed");
        } catch (...) {
            while (created) MH_RemoveHook(image + guards[--created].rva);
            throw;
        }
        // Apply can partially succeed. Retain every forwarding trampoline on failure.
        if (MH_ApplyQueued() != MH_OK) return;
        for (std::size_t i = 0; i < std::size(guards); ++i)
            native_ui::remember_hook(image + guards[i].rva, originals[i], guards[i].digest, replacements[i]);
        ready = true;
    });
    if (!ready || image != verified_image) throw std::runtime_error("native work hooks are incomplete");
}
bool run_if_idle(const std::function<void()>& operation) {
    if (!ready) throw std::runtime_error("native work hooks are unavailable");
    for (std::size_t i = 0; i < std::size(guards); ++i)
        if (!native_ui::owned_hook_matches(image + guards[i].rva, replacements[i]))
            throw std::runtime_error("native work hook ownership changed");
    auto hold = gate.try_hold();
    if (!hold || !idle()) return false;
    operation();
    return true;
}
}  // namespace sandloader::native_work
