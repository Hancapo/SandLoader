#pragma once
#include "sandloader/loader.hpp"
#include <memory>

namespace sandloader {
struct ModifierValue {
    std::uint32_t variable;
    float a, b;
    bool operator==(const ModifierValue&) const = default;
};
struct ModifierSpec {
    std::uint32_t hash, flags;
    std::vector<ModifierValue> values;
};
struct ModifierFunctions {
    void* (*allocate)(std::size_t, std::size_t);
    void (*release)(void*);
    void (*lock)(void*);
    void (*unlock)(void*);
    using Less = bool (*)(const void*, const void*);
    void (*sort)(void*, void*, std::int64_t, Less);
    Less less;
    std::int32_t (*find_index)(void*, const std::uint32_t*);
};
// Run staging and commit/rollback on the serialized game boundary. Retain until
// readers of replaced arrays have drained; destruction frees only inactive storage.
class NativeModifierChange {
    struct State;
    std::unique_ptr<State> state_;

public:
    NativeModifierChange(void* manager, void* cache, void* cache_lock, ModifierFunctions,
                         std::span<const ModifierSpec> current, std::span<const ModifierSpec> next,
                         std::span<std::uint8_t> ambient_types = {});
    ~NativeModifierChange();
    NativeModifierChange(const NativeModifierChange&) = delete;
    NativeModifierChange& operator=(const NativeModifierChange&) = delete;
    void commit();
    void rollback();
};
}  // namespace sandloader
