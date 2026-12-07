#include "native_archetypes.hpp"
#include "native_streaming.hpp"
#include "core/native_ui.hpp"
#include <MinHook.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <exception>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <unordered_set>

namespace sandloader {
namespace {
struct ModelNode {
    std::uint32_t hash, model;
    ModelNode* next;
};
struct ModelNodePool {
    void* storage;
    unsigned used, padding;
    ModelNode* free;
};
struct ModelMap {
    ModelNode** buckets;
    std::uint16_t size, count;
    unsigned padding;
    ModelNodePool* pool;
    std::uint64_t flags;
};
struct ModelPool {
    void* vtable;
    std::uint8_t* data;
    unsigned capacity, padding;
    std::size_t free_count, stride;
    void* free;
};
static_assert(sizeof(ModelNode) == 16 && sizeof(ModelMap) == 32 && sizeof(ModelPool) == 48);
struct ModelAllocators {
    void* (*allocate)(void*, std::size_t);
    void (*release)(void*, void*);
    ModelNode* (*insert)(ModelMap*, const unsigned*, const unsigned*);
};
class RegistryChange {
    struct Entry {
        unsigned hash;
        std::uint16_t index;
        std::uint8_t *before = nullptr, *after = nullptr;
        ModelNode *old_node = nullptr, *new_node = nullptr;
        bool desired = false, reserved = false;
    };
    struct Link {
        ModelNode** address;
        ModelNode* before;
        ModelNode* after;
    };
    ModelMap& map_;
    ModelPool& pool_;
    unsigned* valid_;
    ModelAllocators alloc_;
    ModelNode** buckets_;
    ModelNodePool* nodes_;
    unsigned size_, count_, owner_, next_count_;
    std::uint8_t* data_;
    unsigned capacity_;
    std::vector<Entry> entries_;
    std::vector<Link> links_;
    bool applied_ = false;
    std::uint8_t*& slot(unsigned index) const { return *reinterpret_cast<std::uint8_t**>(data_ + 8ull * index); }
    bool valid(unsigned index) const { return (valid_[index / 32] & (1u << (index % 32))) != 0; }
    void set_valid(unsigned index, bool value) const {
        auto mask = 1u << (index % 32);
        if (value)
            valid_[index / 32] |= mask;
        else
            valid_[index / 32] &= ~mask;
    }
    void release_node(ModelNode* node) noexcept {
        std::memcpy(node, &nodes_->free, sizeof(nodes_->free));
        nodes_->free = node;
        --nodes_->used;
    }
    void cleanup() noexcept {
        for (auto& e : entries_) {
            // A conflicting writer may have claimed a reserved slot; never free its object.
            if ((applied_ ? !e.desired : e.reserved) && !valid(e.index) && !slot(e.index))
                alloc_.release(&pool_, data_ + 8ull * e.index);
            auto node = applied_ ? (e.desired ? nullptr : e.old_node) : e.new_node;
            if (node) release_node(node);
        }
    }
    void validate(bool after) const {
        if (map_.buckets != buckets_ || map_.pool != nodes_ || map_.size != size_ ||
            map_.count != (after ? next_count_ : count_) || pool_.data != data_ || pool_.capacity != capacity_ ||
            pool_.stride != 8)
            throw std::runtime_error("native model registry changed during staging");
        for (const auto& link : links_)
            if (*link.address != (after ? link.after : link.before))
                throw std::runtime_error("native model hash chain changed");
        for (const auto& e : entries_) {
            auto object = after ? e.after : e.before;
            if (slot(e.index) != object || valid(e.index) != (object != nullptr))
                throw std::runtime_error("native model slot changed during staging");
            if (object && (*reinterpret_cast<unsigned*>(object + 24) != e.hash ||
                           *reinterpret_cast<std::uint16_t*>(object + 108) != e.index || (object[83] & 0x80)))
                throw std::runtime_error("native model object identity changed");
            auto node = e.old_node ? e.old_node : e.new_node;
            if (node->hash != e.hash || node->model != (e.index | (owner_ << 16)))
                throw std::runtime_error("native model identity changed during staging");
            if (e.desired && (!e.after || *reinterpret_cast<unsigned*>(e.after + 24) != e.hash ||
                              *reinterpret_cast<std::uint16_t*>(e.after + 108) != e.index || (e.after[83] & 0x80)))
                throw std::runtime_error("staged cloud model has not finished registration");
        }
    }

public:
    RegistryChange(ModelMap& map, ModelPool& pool, unsigned* valid, ModelAllocators alloc, unsigned owner,
                   std::span<const ArchetypeBinding> existing, std::span<const unsigned> names)
        : map_(map),
          pool_(pool),
          valid_(valid),
          alloc_(alloc),
          buckets_(map.buckets),
          nodes_(map.pool),
          size_(map.size),
          count_(map.count),
          owner_(owner),
          next_count_(map.count),
          data_(pool.data),
          capacity_(pool.capacity) {
        if (owner > 0xfff || !buckets_ || !size_ || !nodes_ || !data_ || !valid || pool.stride != 8 ||
            capacity_ > 65535 || !alloc.allocate || !alloc.release || !alloc.insert)
            throw std::runtime_error("unsupported native model registry");
        entries_.reserve(existing.size() + names.size());
        std::unordered_set<unsigned> old_names, old_indices, desired;
        for (const auto& b : existing) {
            if (b.streamed || !b.object || !old_names.insert(b.name).second ||
                !old_indices.insert(b.model_index).second || b.model_index >= capacity_ ||
                slot(b.model_index) != b.object || !this->valid(b.model_index))
                throw std::runtime_error("invalid permanent cloud model baseline");
            ModelNode* node = buckets_[b.name % size_];
            std::unordered_set<ModelNode*> visited;
            while (node && node->hash != b.name) {
                if (!visited.insert(node).second) throw std::runtime_error("cyclic model hash chain");
                node = node->next;
            }
            if (!node || node->model != (b.model_index | (owner << 16)))
                throw std::runtime_error("cloud model owner changed");
            entries_.push_back({b.name, b.model_index, b.object, nullptr, node});
        }
        for (auto name : names) {
            if (!desired.insert(name).second) throw std::runtime_error("duplicate staged model name");
            auto found = std::find_if(entries_.begin(), entries_.end(), [&](const auto& e) { return e.hash == name; });
            if (found != entries_.end()) {
                found->desired = true;
                continue;
            }
            std::unordered_set<ModelNode*> visited;
            for (auto node = buckets_[name % size_]; node; node = node->next) {
                if (!visited.insert(node).second) throw std::runtime_error("cyclic model hash chain");
                if (node->hash == name) throw std::runtime_error("new cloud model conflicts with another type file");
            }
            entries_.push_back({name, 0, nullptr, nullptr, nullptr, nullptr, true});
        }
        auto added = std::count_if(entries_.begin(), entries_.end(), [](const auto& e) { return !e.before; });
        auto removed = std::count_if(entries_.begin(), entries_.end(), [](const auto& e) { return !e.desired; });
        if (removed > count_ || count_ - removed + added > 65535 || static_cast<std::size_t>(added) > pool.free_count)
            throw std::runtime_error("insufficient native cloud model capacity");
        next_count_ = static_cast<unsigned>(count_ - removed + added);
        {
            std::unordered_set<void*> seen_slots;
            auto slot_head = pool_.free;
            std::unordered_set<ModelNode*> seen_nodes;
            auto node_head = nodes_->free;
            for (decltype(added) i = 0; i < added; ++i) {
                auto offset = reinterpret_cast<std::uintptr_t>(slot_head) - reinterpret_cast<std::uintptr_t>(data_);
                if (!slot_head || !seen_slots.insert(slot_head).second || offset % 8 || offset / 8 >= capacity_ ||
                    this->valid(static_cast<unsigned>(offset / 8)))
                    throw std::runtime_error("invalid free model slot chain");
                if (!node_head) throw std::bad_alloc();
                if (!seen_nodes.insert(node_head).second) throw std::runtime_error("cyclic free model node chain");
                std::memcpy(&slot_head, slot_head, sizeof(slot_head));
                std::memcpy(&node_head, node_head, sizeof(node_head));
            }
        }
        try {
            for (auto& e : entries_)
                if (!e.before) {
                    if (!nodes_->free || !pool_.free || !pool_.free_count) throw std::bad_alloc();
                    auto pointer = static_cast<std::uint8_t*>(pool_.free);
                    auto offset = reinterpret_cast<std::uintptr_t>(pointer) - reinterpret_cast<std::uintptr_t>(data_);
                    if (offset % 8 || offset / 8 >= capacity_ || this->valid(static_cast<unsigned>(offset / 8)))
                        throw std::runtime_error("invalid free model pool slot");
                    e.index = static_cast<std::uint16_t>(offset / 8);
                    if (alloc_.allocate(&pool_, 8) != pointer)
                        throw std::runtime_error("model allocator changed its free slot");
                    e.reserved = true;
                    slot(e.index) = nullptr;
                    ModelNode* heads[2]{};
                    ModelMap temporary{heads, 2, 0, 0, nodes_, 0};
                    unsigned model = e.index | (owner << 16);
                    e.new_node = alloc_.insert(&temporary, &e.hash, &model);
                    if (!e.new_node || e.new_node->hash != e.hash || e.new_node->model != model)
                        throw std::runtime_error("native model node allocation failed");
                }
            std::unordered_set<unsigned> affected;
            for (const auto& e : entries_) affected.insert(e.hash % size_);
            for (auto bucket : affected) {
                std::vector<ModelNode*> chain;
                for (const auto& e : entries_)
                    if (e.new_node && e.hash % size_ == bucket) chain.push_back(e.new_node);
                std::unordered_set<ModelNode*> visited;
                for (auto node = buckets_[bucket]; node; node = node->next) {
                    if (!visited.insert(node).second) throw std::runtime_error("cyclic model hash chain");
                    auto found = std::find_if(entries_.begin(), entries_.end(),
                                              [&](const auto& e) { return e.old_node == node; });
                    if (found == entries_.end() || found->desired) chain.push_back(node);
                }
                links_.push_back({buckets_ + bucket, buckets_[bucket], chain.empty() ? nullptr : chain.front()});
                for (std::size_t i = 0; i < chain.size(); ++i) {
                    auto next = i + 1 < chain.size() ? chain[i + 1] : nullptr;
                    auto fresh = std::any_of(entries_.begin(), entries_.end(),
                                             [&](const auto& e) { return e.new_node == chain[i]; });
                    if (fresh)
                        chain[i]->next = next;
                    else if (chain[i]->next != next)
                        links_.push_back({&chain[i]->next, chain[i]->next, next});
                }
            }
        } catch (...) {
            cleanup();
            throw;
        }
    }
    ~RegistryChange() { cleanup(); }
    unsigned assign(unsigned name, std::uint8_t* object) {
        if (applied_ || !object || *reinterpret_cast<unsigned*>(object + 24) != name)
            throw std::runtime_error("invalid staged cloud model");
        auto e = std::find_if(entries_.begin(), entries_.end(),
                              [&](const auto& entry) { return entry.desired && entry.hash == name; });
        if (e == entries_.end() || e->after || std::any_of(entries_.begin(), entries_.end(), [&](const auto& entry) {
                return entry.before == object || entry.after == object;
            }))
            throw std::runtime_error("unexpected staged model registration");
        object[83] &= ~0x80u;
        *reinterpret_cast<std::uint16_t*>(object + 108) = e->index;
        e->after = object;
        return e->index;
    }
    void commit() {
        if (applied_) throw std::runtime_error("model registry already committed");
        validate(false);
        for (auto& e : entries_) {
            slot(e.index) = e.after;
            set_valid(e.index, e.after != nullptr);
        }
        for (auto& link : links_) *link.address = link.after;
        map_.count = static_cast<std::uint16_t>(next_count_);
        applied_ = true;
    }
    void rollback() {
        if (!applied_) return;
        validate(true);
        for (auto& e : entries_) {
            slot(e.index) = e.before;
            set_valid(e.index, e.before != nullptr);
        }
        for (auto& link : links_) *link.address = link.before;
        map_.count = static_cast<std::uint16_t>(count_);
        applied_ = false;
    }
    std::vector<std::uint8_t*> inactive_objects() const {
        std::vector<std::uint8_t*> result;
        for (const auto& e : entries_)
            if (auto object = applied_ ? e.before : e.after) result.push_back(object);
        return result;
    }
};
struct ModelArray {
    std::uint8_t* data;
    std::uint16_t count, capacity;
    unsigned padding;
};
static_assert(sizeof(ModelArray) == 16);
std::array<std::uint8_t*, 4096> owned_factory_storage{};
struct ModelFunctions {
    void (*reserve)(ModelArray*, int);
    void (*initialize)(std::uint8_t*, unsigned, std::uint8_t*, bool);
    void (*shutdown)(std::uint8_t*);
    void (*destroy)(std::uint8_t*, int);
    void (*release)(void*);
    std::function<int*(std::uint8_t*)> texture_field;
};
struct ModelRegistration {
    RegistryChange& registry;
    unsigned owner;
    std::uint8_t* object = nullptr;
    std::exception_ptr error;
};
thread_local ModelRegistration* active_model_registration = nullptr;
thread_local std::uint8_t* retiring_model = nullptr;
using RegisterModel = unsigned (*)(std::uint8_t*, unsigned, bool);
using UnregisterModel = void (*)(std::uint8_t*);
RegisterModel original_model_register = nullptr;
UnregisterModel original_model_unregister = nullptr;
unsigned model_register_hook(std::uint8_t* object, unsigned owner, bool special) noexcept {
    auto scope = active_model_registration;
    if (!scope || scope->object != object) return original_model_register(object, owner, special);
    try {
        if (scope->error) return 0xffff;
        if (owner != scope->owner || special) throw std::runtime_error("unexpected cloud model registration owner");
        return scope->registry.assign(*reinterpret_cast<unsigned*>(object + 24), object);
    } catch (...) {
        scope->error = std::current_exception();
        return 0xffff;
    }
}
void model_unregister_hook(std::uint8_t* object) noexcept {
    // Native unregistration can remove a replacement even when its pointer differs.
    if (object != retiring_model) original_model_unregister(object);
}
class ModelArrayChange {
    ModelArray& target_;
    RegistryChange& registry_;
    ModelArray before_, after_{};
    std::uint8_t*& owned_storage_;
    std::uint8_t* owned_before_;
    ModelFunctions functions_;
    struct TextureBinding {
        int* target;
        int before, after;
    };
    std::vector<TextureBinding> textures_;
    bool applied_ = false;
    static void drained(const ModelArray& array) {
        if (array.count > array.capacity || (array.capacity && !array.data))
            throw std::runtime_error("invalid native cloud model array");
        for (unsigned i = 0; i < array.capacity; ++i) {
            auto object = array.data + 176ull * i;
            if (*reinterpret_cast<unsigned*>(object + 16) || (object[83] & 0x80))
                throw std::runtime_error("cloud model consumers have not drained");
            if (i >= array.count && *reinterpret_cast<std::uint16_t*>(object + 108) != 0xffff)
                throw std::runtime_error("unused cloud factory storage contains a registered model");
        }
    }
    void validate() const {
        const auto& expected = applied_ ? after_ : before_;
        if (std::memcmp(&target_, &expected, sizeof(target_)))
            throw std::runtime_error("cloud factory storage changed");
        if (owned_storage_ != (applied_ ? after_.data : owned_before_))
            throw std::runtime_error("cloud factory storage ownership changed");
        drained(before_);
        drained(after_);
        for (const auto& binding : textures_)
            if (*binding.target != (applied_ ? binding.after : binding.before))
                throw std::runtime_error("cloud drawable texture binding changed");
    }
    void destroy(ModelArray& array, bool owned = true) noexcept {
        auto previous = retiring_model;
        for (unsigned i = 0; i < array.count; ++i) {
            retiring_model = array.data + 176ull * i;
            functions_.shutdown(retiring_model);
        }
        for (unsigned i = 0; i < array.capacity; ++i) {
            retiring_model = array.data + 176ull * i;
            functions_.destroy(retiring_model, 0);
        }
        retiring_model = previous;
        // shortcut: retain initial borrowed storage until its allocating heap is verified; replacements are released normally.
        if (array.data && owned) functions_.release(array.data);
        array = {};
    }

public:
    ModelArrayChange(ModelArray& target, RegistryChange& registry, unsigned owner,
                     std::span<std::uint8_t* const> definitions, ModelFunctions functions,
                     std::span<const ArchetypeBinding> baseline, std::uint8_t*& owned_storage)
        : target_(target),
          registry_(registry),
          before_(target),
          owned_storage_(owned_storage),
          owned_before_(owned_storage),
          functions_(functions) {
        if (owned_before_ && owned_before_ != before_.data)
            throw std::runtime_error("cloud factory storage ownership changed");
        if (active_model_registration || definitions.size() > 65535 || before_.count != baseline.size() ||
            !functions.reserve || !functions.initialize || !functions.shutdown || !functions.destroy ||
            !functions.release || !functions.texture_field)
            throw std::runtime_error("unsupported cloud model construction");
        drained(before_);
        for (unsigned i = 0; i < before_.count; ++i) {
            auto object = before_.data + 176ull * i;
            if (std::none_of(baseline.begin(), baseline.end(), [&](const auto& b) { return b.object == object; }))
                throw std::runtime_error("cloud factory and registry disagree");
        }
        ModelRegistration scope{registry, owner};
        try {
            functions_.reserve(&after_, static_cast<int>(definitions.size()));
            if (after_.capacity != definitions.size() || (after_.capacity && !after_.data))
                throw std::runtime_error("native cloud model allocation failed");
            active_model_registration = &scope;
            for (auto definition : definitions) {
                auto field = functions_.texture_field(definition);
                if (!field ||
                    std::any_of(textures_.begin(), textures_.end(), [&](const auto& b) { return b.target == field; }))
                    throw std::runtime_error("invalid or aliased cloud drawable texture binding");
                textures_.push_back({field, *field, *field});
                auto& texture = textures_.back();
                scope.object = after_.data + 176ull * after_.count++;
                try {
                    functions_.initialize(scope.object, owner, definition, true);
                } catch (...) {
                    *field = texture.before;
                    throw;
                }
                texture.after = *field;
                *field = texture.before;
                if (scope.error) std::rethrow_exception(scope.error);
                if (*reinterpret_cast<std::uint16_t*>(scope.object + 108) == 0xffff || (scope.object[83] & 0x80))
                    throw std::runtime_error("cloud model bypassed staged registration");
            }
            active_model_registration = nullptr;
        } catch (...) {
            active_model_registration = nullptr;
            destroy(after_);
            throw;
        }
    }
    ~ModelArrayChange() { destroy(applied_ ? before_ : after_, !applied_ || owned_before_ != nullptr); }
    void commit() {
        if (applied_) throw std::runtime_error("cloud factory already committed");
        validate();
        registry_.commit();
        for (const auto& texture : textures_) *texture.target = texture.after;
        target_ = after_;
        owned_storage_ = after_.data;
        applied_ = true;
    }
    void rollback() {
        if (!applied_) return;
        validate();
        registry_.rollback();
        for (const auto& texture : textures_) *texture.target = texture.before;
        target_ = before_;
        owned_storage_ = owned_before_;
        applied_ = false;
    }
};
void initialize_model_hooks(std::uint8_t* image) {
    static std::mutex mutex;
    static std::uint8_t* installed_image = nullptr;
    std::lock_guard lock(mutex);
    if (installed_image) {
        if (installed_image != image) throw std::runtime_error("model hooks belong to another image");
        return;
    }
    struct Guard {
        std::size_t rva, size;
        const char* sha;
    };
    for (const auto& guard :
         std::array{Guard{0xfe8180, 281, "ef34d3511bd8f8d726fd63710898039fe71c6e9eb778281e5e0936d786e7e0df"},
                    Guard{0xfe7a30, 393, "f669fcf3cbb06456681da99ce54b9447e48bac10d5b9d6a0a693f9b7de5e372c"}})
        if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
            throw std::runtime_error("unsupported native model registration hook");
    auto status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED)
        throw std::runtime_error("model hooks could not initialize");
    auto registration = image + 0xfe8180, unregistration = image + 0xfe7a30;
    if (MH_CreateHook(registration, reinterpret_cast<void*>(&model_register_hook),
                      reinterpret_cast<void**>(&original_model_register)) != MH_OK)
        throw std::runtime_error("model registration hook unavailable");
    bool created_unregister = false;
    try {
        if (MH_CreateHook(unregistration, reinterpret_cast<void*>(&model_unregister_hook),
                          reinterpret_cast<void**>(&original_model_unregister)) != MH_OK)
            throw std::runtime_error("model unregistration hook unavailable");
        created_unregister = true;
        if (MH_QueueEnableHook(registration) != MH_OK || MH_QueueEnableHook(unregistration) != MH_OK ||
            MH_ApplyQueued() != MH_OK)
            throw std::runtime_error("model hooks could not be enabled");
        installed_image = image;
    } catch (...) {
        if (created_unregister) {
            MH_DisableHook(unregistration);
            MH_RemoveHook(unregistration);
        }
        MH_DisableHook(registration);
        MH_RemoveHook(registration);
        throw;
    }
}
ModelArray* factory_array(std::uint8_t* image, unsigned owner) {
    auto factories = *reinterpret_cast<std::uint8_t***>(image + 0x29c87b8);
    auto count = *reinterpret_cast<std::uint16_t*>(image + 0x29c87c0);
    if (!factories || count < 2 || count > 64 || !factories[1] ||
        *reinterpret_cast<std::uint8_t**>(factories[1]) != image + 0x2671de0)
        throw std::runtime_error("native cloud model factory unavailable");
    auto factory = factories[1];
    auto buckets = *reinterpret_cast<std::uint8_t***>(factory + 8);
    auto size = *reinterpret_cast<std::uint16_t*>(factory + 16);
    if (!buckets || !size) throw std::runtime_error("native cloud factory storage unavailable");
    std::unordered_set<std::uint8_t*> visited;
    for (auto node = buckets[owner % size]; node; node = *reinterpret_cast<std::uint8_t**>(node + 16)) {
        if (!visited.insert(node).second || visited.size() > 4096)
            throw std::runtime_error("invalid cloud factory storage chain");
        if (*reinterpret_cast<unsigned*>(node) == owner) {
            auto array = *reinterpret_cast<ModelArray**>(node + 8);
            if (!array || array->count > array->capacity || (array->capacity && !array->data)) break;
            for (unsigned i = 0; i < array->capacity; ++i)
                if (*reinterpret_cast<std::uint8_t**>(array->data + 176ull * i) != image + 0x2671580)
                    throw std::runtime_error("unsupported model in cloud factory storage");
            return array;
        }
    }
    throw std::runtime_error("cloud factory owner is not registered");
}
int* drawable_texture_field(std::uint8_t* image, std::uint8_t* definition) {
    // A lookup with texture=-1 only fills these model fields; it does not bind or load assets.
    alignas(16) std::array<std::uint8_t, 176> probe{};
    reinterpret_cast<bool (*)(void*, const unsigned*, int, bool)>(image + 0xfe84e0)(
        probe.data(), reinterpret_cast<unsigned*>(definition + 88), -1, false);
    auto index = *reinterpret_cast<unsigned*>(probe.data() + 100);
    auto pool = *reinterpret_cast<std::uint8_t**>(image + 0x3ed62a8);
    auto valid = *reinterpret_cast<std::uint8_t**>(image + 0x3ed62b0);
    auto capacity = *reinterpret_cast<unsigned*>(image + 0x3ed62b8);
    auto stride = *reinterpret_cast<unsigned*>(image + 0x3ed62bc);
    if (probe[96] != 2 || !pool || !valid || index >= capacity || (valid[index] & 0x80) || stride < 28 || stride > 4096)
        throw std::runtime_error("cloud drawable is not registered in the replacement archive");
    return reinterpret_cast<int*>(pool + std::size_t(index) * stride + 24);
}
}  // namespace
void validate_cloud_archetype(const std::uint8_t* image, const std::uint8_t* definition) {
    if (!image || !definition || *reinterpret_cast<const std::uint8_t* const*>(definition) != image + 0x262afb0 ||
        *reinterpret_cast<const std::uint16_t*>(definition + 128) ||
        *reinterpret_cast<const unsigned*>(definition + 96) || *reinterpret_cast<const unsigned*>(definition + 100) ||
        *reinterpret_cast<const unsigned*>(definition + 104))
        throw std::runtime_error("cloud reload requires simple drawable archetypes without extensions");
}
struct NativeArchetypeChange::Impl {
    std::unique_ptr<RegistryChange> change;
    std::unique_ptr<ModelArrayChange> array;
    std::uint8_t* image_;
    unsigned owner_;
    ModelArray* target_;
    Impl(std::uint8_t* image, std::uint16_t owner, std::span<std::uint8_t* const> definitions)
        : image_(image), owner_(owner) {
        if (owner > 0xfff || definitions.size() > 65535) throw std::runtime_error("invalid cloud model catalog size");
        NativeStreaming streaming(image);
        struct Guard {
            std::size_t rva, size;
            const char* sha;
        };
        for (const auto& guard :
             std::array{Guard{0x1e700f0, 45, "a6cd5150f3caacf8b5bb72068ba166b6cc93e48f975b007804b8c47ae6ed7f05"},
                        Guard{0x1e70120, 21, "33a58583e151c0e77522feeca0490b140c4aa07eba78a0e5a3e4e24fee6ba396"},
                        Guard{0xff0640, 271, "d376492ab7578f6cb2d4e3f52f088e6f69fca64a6eb7b4d3754627dae78f6dc0"},
                        Guard{0x136dd40, 321, "acaa054d7c5a881826a70b79f363c0f7705544b2c82098e5ee837b9db32e6e1e"},
                        Guard{0x132db00, 58, "aaa01cd1668cb5c79a03e0d3669e62504643e7c6ba9aec763a5ca99d91de3345"},
                        Guard{0xfe7cc0, 963, "e1a6a6a8f94847702ad36645b5f432fb2a3d16bacd2f13e9578fb980a496089d"},
                        Guard{0x132ddd0, 129, "764ef3403bde39a958339f1e04edaf8f5cfd8988c0f542a3f6ca1ce9658754ad"},
                        Guard{0x136c9d0, 115, "b5e5aabd018e372d7d39e5643d3250745166db26f6dfb3c5498f44ad08941c96"},
                        Guard{0xfe7930, 248, "21fe4b0aee63b6752d7d477a3f737d534c70abc8c3dd06e58a442a52fb741858"},
                        Guard{0x18d0, 97, "86d77611b619e083e10e2e4f04ddc8ca4bf815175f27969a82fd5998a2c0dae9"},
                        Guard{0xc5c660, 68, "69f04d1810d87eac69c5d380b526af7a67a5e987281050d11a6720406e338903"},
                        Guard{0xfe84e0, 381, "4d1ebd49dfb233bea040c354a8d0b1ff029df04277c7466f5aac9b476c4c2bf0"}})
            if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
                throw std::runtime_error("unsupported native model registry allocator");
        auto existing = streaming.archetypes(owner);
        target_ = factory_array(image, owner);
        std::vector<unsigned> names;
        for (auto definition : definitions) {
            validate_cloud_archetype(image, definition);
            names.push_back(*reinterpret_cast<unsigned*>(definition + 88));
        }
        // FE7CC0 inlines streamed registration; it must take the permanent branch.
        if (!(streaming.map_type(owner).flags & 4)) throw std::runtime_error("cloud map type is not permanent");
        initialize_model_hooks(image);
        change = std::make_unique<RegistryChange>(
            *reinterpret_cast<ModelMap*>(image + 0x444aff0), *reinterpret_cast<ModelPool*>(image + 0x444af88),
            *reinterpret_cast<unsigned**>(image + 0x444afc0),
            ModelAllocators{
                reinterpret_cast<void* (*)(void*, std::size_t)>(image + 0x1e700f0),
                reinterpret_cast<void (*)(void*, void*)>(image + 0x1e70120),
                reinterpret_cast<ModelNode* (*)(ModelMap*, const unsigned*, const unsigned*)>(image + 0xff0640)},
            owner, existing, names);
        array = std::make_unique<ModelArrayChange>(
            *target_, *change, owner, definitions,
            ModelFunctions{reinterpret_cast<decltype(ModelFunctions::reserve)>(image + 0x136dd40),
                           reinterpret_cast<decltype(ModelFunctions::initialize)>(image + 0x132db00),
                           reinterpret_cast<decltype(ModelFunctions::shutdown)>(image + 0x132ddd0),
                           reinterpret_cast<decltype(ModelFunctions::destroy)>(image + 0x136c9d0),
                           reinterpret_cast<decltype(ModelFunctions::release)>(image + 0x18d0),
                           [image](std::uint8_t* definition) { return drawable_texture_field(image, definition); }},
            existing, owned_factory_storage[owner]);
    }
    void validate_factory() const {
        if (factory_array(image_, owner_) != target_) throw std::runtime_error("cloud factory owner changed");
    }
};
NativeArchetypeChange::NativeArchetypeChange(std::uint8_t* image, std::uint16_t owner,
                                             std::span<std::uint8_t* const> definitions)
    : impl_(std::make_unique<Impl>(image, owner, definitions)) {}
NativeArchetypeChange::~NativeArchetypeChange() = default;
void NativeArchetypeChange::commit() {
    impl_->validate_factory();
    impl_->array->commit();
}
void NativeArchetypeChange::rollback() {
    impl_->validate_factory();
    impl_->array->rollback();
}
}  // namespace sandloader
