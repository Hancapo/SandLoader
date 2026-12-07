#include "native_map_types.hpp"
#include "native_streaming.hpp"
#include "core/native_ui.hpp"
#include <MinHook.h>
#include <array>
#include <atomic>
#include <cstring>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <unordered_set>
#include <vector>

namespace sandloader {
namespace {
struct TypeLoadInstance {
    std::uint8_t* root;
    void* storage;
    std::uint8_t state, resource;
    std::array<std::uint8_t, 6> padding;
};
struct alignas(16) CloudDefinition {
    std::array<std::uint8_t, 144> bytes;
};
static_assert(sizeof(TypeLoadInstance) == 24 && sizeof(CloudDefinition) == 144);
void request_type(bool& requested, const StreamingState& state, const std::function<bool()>& request) {
    if (requested) return;
    if (!state.unloaded() || !state.handle || state.handle == UINT32_MAX)
        throw std::runtime_error("replacement YTYP request requires an unloaded registered slot");
    // Rejection may still queue the parent archive; retain cancellation ownership.
    requested = true;
    if (!request()) throw std::runtime_error("native streaming rejected the replacement YTYP request");
}
bool cancel_type(bool& requested, const std::function<StreamingState()>& inspect, const std::function<void()>& clear,
                 const std::function<bool()>& release, const std::function<bool()>& drain) {
    if (!requested) return true;
    clear();
    auto state = inspect();
    if (!state.unloaded()) {
        if ((state.flags & 3) == 1 && state.resident)
            release();
        else
            drain();
        if (!inspect().unloaded()) return false;
    }
    requested = false;
    return true;
}
struct TypeFunctions {
    std::uint8_t* (*create)();
    void (*unload)(std::uint8_t*, TypeLoadInstance*, void*, bool);
    void (*set)(std::uint8_t*, unsigned, std::uint8_t*);
    std::uintptr_t (*add_ref)(std::uint8_t*, unsigned, int);
};
std::vector<CloudDefinition> copy_definitions(std::uint8_t* image, std::uint8_t* root, unsigned name) {
    if (!root || *reinterpret_cast<std::uint8_t**>(root) != image + 0x262c660 ||
        *reinterpret_cast<unsigned*>(root + 40) != name || *reinterpret_cast<std::uint16_t*>(root + 16) ||
        *reinterpret_cast<std::uint16_t*>(root + 56) || *reinterpret_cast<std::uint16_t*>(root + 72))
        throw std::runtime_error(
            "cloud YTYP must have the expected name and no extensions, dependencies or composites");
    auto count = *reinterpret_cast<std::uint16_t*>(root + 32);
    auto capacity = *reinterpret_cast<std::uint16_t*>(root + 34);
    auto definitions = *reinterpret_cast<std::uint8_t***>(root + 24);
    if (count > capacity || (count && !definitions)) throw std::runtime_error("invalid parsed cloud YTYP array");
    std::vector<CloudDefinition> result(count);
    std::unordered_set<unsigned> names;
    for (unsigned i = 0; i < count; ++i) {
        auto definition = definitions[i];
        validate_cloud_archetype(image, definition);
        if (!names.insert(*reinterpret_cast<unsigned*>(definition + 88)).second)
            throw std::runtime_error("duplicate cloud archetype name in parsed YTYP");
        std::memcpy(result[i].bytes.data(), definition, 144);
        // Empty native arrays can still own storage that the loader is about to free.
        std::memset(result[i].bytes.data() + 120, 0, 12);
    }
    return result;
}
class TypeCapture {
    std::uint8_t *image_, *entry_;
    unsigned name_;
    TypeFunctions functions_;
    mutable std::mutex mutex_;
    std::atomic<bool> complete_ = false;
    bool taken_ = false;
    std::exception_ptr error_;
    std::vector<CloudDefinition> definitions_;
    void fail(const char* message) noexcept {
        try {
            throw std::runtime_error(message);
        } catch (...) { error_ = std::current_exception(); }
    }

public:
    std::uint8_t* const module;
    const unsigned owner;
    TypeCapture(std::uint8_t* image, std::uint8_t* store, unsigned type, std::uint8_t* entry, TypeFunctions functions)
        : image_(image),
          entry_(entry),
          name_(*reinterpret_cast<unsigned*>(entry + 12)),
          functions_(functions),
          module(store),
          owner(type) {}
    std::uintptr_t finish(TypeLoadInstance* incoming) {
        std::lock_guard lock(mutex_);
        if (complete_ || *reinterpret_cast<void**>(entry_)) {
            fail("cloud YTYP completion arrived twice or before the old resource unloaded");
            functions_.unload(module + 160, incoming, *reinterpret_cast<void**>(module + 160), true);
            complete_ = true;
            return reinterpret_cast<std::uintptr_t>(entry_);
        }
        try {
            definitions_ = copy_definitions(image_, incoming->root, name_);
        } catch (...) { error_ = std::current_exception(); }

        // Preserve FinishLoading's resource ownership even when capture fails.
        auto contents = functions_.create();
        std::memcpy(contents + 16, incoming, sizeof(*incoming));
        *reinterpret_cast<unsigned*>(contents + 8) = name_;
        auto& flags = *reinterpret_cast<std::uint16_t*>(entry_ + 16);
        auto temporary = (flags & 0x204) != 0x200;
        bool in_place = (incoming->state & 0xfe) == 2;
        flags = static_cast<std::uint16_t>((flags & ~0xe0u) | (in_place ? 0xc0u : 0u) |
                                           (incoming->state >= 2 ? 0x20u : 0u));
        functions_.set(module, owner, contents);
        if (temporary)
            functions_.unload(module + 160, reinterpret_cast<TypeLoadInstance*>(contents + 16),
                              *reinterpret_cast<void**>(module + 160), false);
        auto result = functions_.add_ref(module, owner, 2);
        complete_ = true;
        return result;
    }
    bool finished() const { return complete_.load(std::memory_order_acquire); }
    std::vector<CloudDefinition> take() {
        if (!finished()) throw std::runtime_error("cloud YTYP capture is pending");
        std::lock_guard lock(mutex_);
        if (taken_) throw std::runtime_error("cloud YTYP capture is already consumed");
        taken_ = true;
        if (error_) std::rethrow_exception(error_);
        return std::move(definitions_);
    }
};
using FinishType = std::uintptr_t (*)(std::uint8_t*, unsigned, TypeLoadInstance*);
FinishType original_finish_type = nullptr;
std::atomic<std::shared_ptr<TypeCapture>> active_type_capture;
std::uintptr_t finish_type_hook(std::uint8_t* module, unsigned owner, TypeLoadInstance* instance) {
    auto capture = active_type_capture.load(std::memory_order_acquire);
    if (capture && capture->module == module && capture->owner == owner) return capture->finish(instance);
    return original_finish_type(module, owner, instance);
}
bool release_type_capture(std::shared_ptr<TypeCapture> capture) {
    return active_type_capture.compare_exchange_strong(capture, nullptr, std::memory_order_acq_rel);
}
void initialize_type_hook(std::uint8_t* image) {
    static std::mutex mutex;
    static std::uint8_t* installed_image = nullptr;
    std::lock_guard lock(mutex);
    if (installed_image) {
        if (installed_image != image) throw std::runtime_error("YTYP capture hook belongs to another image");
        return;
    }
    struct Guard {
        std::size_t rva, size;
        const char* sha;
    };
    for (const auto& guard :
         std::array{Guard{0xce5270, 1586, "b6d06388c9bcd07f337d9849293f8d3c0165beea201311b38bb818bb5dc90c55"},
                    Guard{0x938230, 330, "349407cd18331cf872b6e4ce12d9be23d302837b3a2df407dc3dfd26c510d273"},
                    Guard{0x939310, 530, "85dea01fe4ac879a94128e83a2d78a7283622122b6e2c4bb778ac43a6b14513d"},
                    Guard{0xc974f0, 63, "de2a60517b419f712a909609c0e125fa82630a2d380f34ec91e9b8472e27fc70"},
                    Guard{0x92b6f0, 57, "6dc3f05ff42062558ffff05ecb2d2c7f8c15770817ada5e520cc793cacc474b7"},
                    Guard{0x32c00, 39, "0d9164cbc65cf14225aa939dcf3f1b6051331dfe56c36d52a0aa1455f7e13946"},
                    Guard{0x272f0, 40, "7625fda6121e410b5ba781077e7300beb814fc09178d8683208828c395fd4e73"},
                    Guard{0xc97540, 38, "2b0fc0f17f8acdbd84baefdf50072849f3f21866922d2a8d76dcf01588e4fcd5"},
                    Guard{0x92b730, 11, "e8c7f1f311fe061a7d305f6ad35b7123f04d6ec1543e9d3f067622884157d86d"},
                    Guard{0xc97400, 225, "9bc82bd47f95aeefc3a80662a8b17f937ecd7bc38f6d84eb799ef5a1586aac43"},
                    Guard{0x92bcb0, 270, "d61e2ea57c7cf94c3697901359916641efce3a84cf359869df8ef5230defedc0"}})
        if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
            throw std::runtime_error("unsupported native YTYP completion function");
    auto status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED)
        throw std::runtime_error("YTYP hook initialization failed");
    auto target = image + 0x938230;
    if (MH_CreateHook(target, reinterpret_cast<void*>(&finish_type_hook),
                      reinterpret_cast<void**>(&original_finish_type)) != MH_OK)
        throw std::runtime_error("YTYP completion hook unavailable");
    if (MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        throw std::runtime_error("YTYP completion hook could not be enabled");
    }
    installed_image = image;
}
}  // namespace
struct NativeMapTypeCapture::Impl {
    std::uint8_t* image;
    std::uint16_t owner;
    NativeStreaming streaming;
    MapTypeBinding binding;
    std::shared_ptr<TypeCapture> capture;
    bool requested = false, cancelled = false;
    StreamingState inspect() const {
        auto current = streaming.map_type(owner);
        if (current.entry != binding.entry || current.name != binding.name ||
            current.streaming_index != binding.streaming_index)
            throw std::runtime_error("cloud map type catalog changed during capture");
        return streaming.inspect(current.streaming_index);
    }
    Impl(std::uint8_t* base, std::uint16_t type)
        : image(base), owner(type), streaming(base), binding(streaming.map_type(type)) {
        if (!(binding.flags & 4) || *reinterpret_cast<std::uint16_t*>(binding.entry + 18))
            throw std::runtime_error("YTYP capture requires a permanent cloud map type without parents");
        initialize_type_hook(image);
        capture = std::make_shared<TypeCapture>(
            image, image + 0x3ed6620, owner, binding.entry,
            TypeFunctions{reinterpret_cast<decltype(TypeFunctions::create)>(image + 0xc974f0),
                          reinterpret_cast<decltype(TypeFunctions::unload)>(image + 0x939310),
                          reinterpret_cast<decltype(TypeFunctions::set)>(image + 0x32c00),
                          reinterpret_cast<decltype(TypeFunctions::add_ref)>(image + 0x272f0)});
        std::shared_ptr<TypeCapture> empty;
        if (!active_type_capture.compare_exchange_strong(empty, capture, std::memory_order_acq_rel))
            throw std::runtime_error("another cloud YTYP capture is already armed");
    }
    ~Impl() { release_type_capture(capture); }
};
NativeMapTypeCapture::NativeMapTypeCapture(std::uint8_t* image, std::uint16_t owner)
    : impl_(std::make_unique<Impl>(image, owner)) {}
NativeMapTypeCapture::~NativeMapTypeCapture() = default;
void NativeMapTypeCapture::request() {
    if (impl_->cancelled || active_type_capture.load(std::memory_order_acquire) != impl_->capture)
        throw std::runtime_error("cloud YTYP capture is no longer armed");
    request_type(impl_->requested, impl_->inspect(), [&] {
        return reinterpret_cast<bool (*)(void*, unsigned, unsigned)>(impl_->image + 0xce5270)(
            impl_->image + 0x42f9e48, impl_->binding.streaming_index, 1);
    });
}
bool NativeMapTypeCapture::cancel() {
    impl_->cancelled = true;
    auto complete = cancel_type(
        impl_->requested, [&] { return impl_->inspect(); },
        [&] {
            impl_->inspect();
            reinterpret_cast<void (*)(void*, unsigned, unsigned)>(impl_->image + 0xcebba0)(
                impl_->image + 0x42f9e48, impl_->binding.streaming_index, 1);
        },
        [&] { return impl_->streaming.release_map_type(impl_->owner); },
        [&] {
            const std::array indices{impl_->binding.streaming_index};
            return impl_->streaming.drain(indices);
        });
    if (complete) release_type_capture(impl_->capture);
    return complete;
}
bool NativeMapTypeCapture::finished() const { return impl_->capture->finished(); }
void NativeMapTypeCapture::finish_restoration() {
    auto state = impl_->inspect();
    if (impl_->cancelled || !impl_->capture->finished() || (state.flags & 3) != 1 || !state.resident ||
        state.references < 1)
        throw std::runtime_error("original cloud YTYP restoration is still pending");
    // The archive transaction retained/restored the original model factory and IDs.
    impl_->capture->take();
    release_type_capture(impl_->capture);
}
std::unique_ptr<NativeArchetypeChange> NativeMapTypeCapture::stage() {
    if (impl_->cancelled) throw std::runtime_error("cloud YTYP capture was cancelled");
    auto state = impl_->inspect();
    if ((state.flags & 3) != 1 || !state.resident || state.references < 1)
        throw std::runtime_error("cloud YTYP streaming completion is still pending");
    auto definitions = impl_->capture->take();
    release_type_capture(impl_->capture);
    std::vector<std::uint8_t*> pointers;
    pointers.reserve(definitions.size());
    for (auto& definition : definitions) pointers.push_back(definition.bytes.data());
    return std::make_unique<NativeArchetypeChange>(impl_->image, impl_->owner, pointers);
}
}  // namespace sandloader
