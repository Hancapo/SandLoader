#include "native_modifiers.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace sandloader {
namespace {
template <class T>
struct ModArray {
    T* data{};
    std::uint16_t count{}, capacity{};
    std::uint32_t padding{};
    bool operator==(const ModArray&) const = default;
};
struct Modifier {
    ModArray<ModifierValue> values;
    std::uint32_t hash{}, padding{};
    ModArray<ModifierValue*>* cache{};
    std::uint32_t flags{};
    std::int32_t cache_index = -1;
};
struct Lookup {
    std::uint32_t hash{}, padding{};
    Modifier* modifier{};
};
struct ModifierManager {
    std::uint64_t prefix{};
    ModArray<float> strengths;
    std::array<std::uint8_t, 40> state{};
    ModArray<Modifier*> modifiers;
    bool sorted{};
    std::array<std::uint8_t, 7> padding{};
    ModArray<Lookup> lookup;
};
struct ModifierCache {
    Modifier* owner{};
    ModArray<ModifierValue*> map;
    std::uint32_t references{}, padding{};
};
static_assert(sizeof(ModifierValue) == 12 && sizeof(Modifier) == 40 && sizeof(Lookup) == 16 &&
              sizeof(ModifierCache) == 32);
static_assert(offsetof(ModifierManager, modifiers) == 64 && offsetof(ModifierManager, lookup) == 88);
template <class T>
std::span<T> checked(ModArray<T> array) {
    if (array.count > array.capacity || (array.capacity && !array.data))
        throw std::runtime_error("invalid native modifier array");
    return {array.data, array.count};
}
struct CacheLock {
    void* token;
    ModifierFunctions functions;
    CacheLock(void* token, ModifierFunctions functions) : token(token), functions(functions) { functions.lock(token); }
    ~CacheLock() { functions.unlock(token); }
};
}  // namespace
struct NativeModifierChange::State {
    ModifierManager* manager{};
    ModifierCache* cache{};
    void* cache_lock{};
    ModifierFunctions functions{};
    ModArray<float> expected_strengths, inactive_strengths;
    ModArray<Modifier*> expected_slots, inactive_slots;
    ModArray<Lookup> expected_lookup, inactive_lookup;
    std::vector<Modifier*> slots_before, new_objects;
    std::vector<float> strengths_before;
    std::array<std::uint8_t, 40> expected_remaps{};
    struct Change {
        Modifier* target;
        ModArray<ModifierValue> expected, inactive;
        std::uint32_t hash, expected_flags, inactive_flags;
        std::vector<ModifierValue> expected_values;
    };
    std::vector<Change> changes;
    struct AmbientChange {
        std::uint8_t* row;
        std::uint32_t hash;
        std::array<std::uint8_t, 10> expected, inactive;
    };
    std::vector<AmbientChange> ambient;
    bool applied = false;
    template <class T>
    void release(ModArray<T>& array) noexcept {
        if (array.capacity && array.data) functions.release(array.data);
        array = {};
    }
    ~State() {
        for (auto& change : changes) release(change.inactive);
        release(inactive_strengths);
        release(inactive_slots);
        release(inactive_lookup);
        if (!applied)
            for (auto object : new_objects) functions.release(object);
    }
    template <class T>
    ModArray<T> copy(std::span<const T> values) {
        if (values.size() > 65535) throw std::runtime_error("native modifier array exceeds 65535 entries");
        if (values.empty()) return {};
        auto data = static_cast<T*>(functions.allocate(values.size_bytes(), alignof(T)));
        if (!data) throw std::bad_alloc();
        std::memcpy(data, values.data(), values.size_bytes());
        auto count = static_cast<std::uint16_t>(values.size());
        return {data, count, count, 0};
    }
    void prepare(std::span<const ModifierSpec> current, std::span<const ModifierSpec> next,
                 std::span<std::uint8_t> ambient_types) {
        if (!manager || !cache || !functions.allocate || !functions.release || !functions.lock || !functions.unlock ||
            !functions.sort || !functions.less || !functions.find_index || !manager->sorted || current.size() > 65535 ||
            next.size() > 65535 || ambient_types.size() % 64 || ambient_types.size() / 64 > 65535)
            throw std::runtime_error("native modifier catalog is not ready");
        expected_slots = manager->modifiers;
        expected_strengths = manager->strengths;
        expected_lookup = manager->lookup;
        expected_remaps = manager->state;
        auto slots = checked(expected_slots);
        auto strengths = checked(expected_strengths);
        auto lookup = checked(expected_lookup);
        if (slots.size() != strengths.size()) throw std::runtime_error("native modifier strength count differs");
        slots_before.assign(slots.begin(), slots.end());
        strengths_before.assign(strengths.begin(), strengths.end());
        std::unordered_map<std::uint32_t, std::vector<Modifier*>> by_hash;
        std::unordered_set<Modifier*> unique, visible, owned;
        std::unordered_set<ModifierValue*> owned_data;
        for (auto modifier : slots) {
            if (!modifier || !unique.insert(modifier).second)
                throw std::runtime_error("duplicate or null native modifier slot");
            checked(modifier->values);
            if (modifier->values.capacity && !owned_data.insert(modifier->values.data).second)
                throw std::runtime_error("native modifier data ownership is aliased");
            by_hash[modifier->hash].push_back(modifier);
        }
        for (const auto& entry : lookup) {
            if (!unique.contains(entry.modifier) || entry.hash != entry.modifier->hash ||
                !visible.insert(entry.modifier).second)
                throw std::runtime_error("invalid native modifier lookup");
        }
        changes.reserve(current.size() + next.size());
        new_objects.reserve(next.size());
        std::unordered_map<Modifier*, std::size_t> positions;
        auto change_for = [&](Modifier* target) -> Change& {
            auto [found, added] = positions.emplace(target, changes.size());
            if (added) {
                auto values = checked(target->values);
                changes.push_back(
                    {target, target->values, {}, target->hash, target->flags, 0, {values.begin(), values.end()}});
            }
            return changes[found->second];
        };
        std::unordered_map<std::uint32_t, std::size_t> occurrence;
        for (const auto& spec : current) {
            auto& matches = by_hash[spec.hash];
            auto index = occurrence[spec.hash]++;
            if (index >= matches.size())
                throw std::runtime_error("current file modifier is missing from the live catalog");
            auto target = matches[index];
            auto values = checked(target->values);
            if (!visible.contains(target) || target->flags != spec.flags ||
                !std::equal(values.begin(), values.end(), spec.values.begin(), spec.values.end()))
                throw std::runtime_error("live modifier values differ from the resolved baseline");
            owned.insert(target);
            change_for(target);
        }
        std::vector<Modifier*> new_slots(slots.begin(), slots.end());
        new_slots.reserve(slots.size() + next.size());
        std::vector<Lookup> new_lookup;
        new_lookup.reserve(lookup.size() + next.size());
        occurrence.clear();
        for (const auto& spec : next) {
            if (spec.values.size() > 429 || std::any_of(spec.values.begin(), spec.values.end(), [](const auto& value) {
                    return value.variable >= 429 || !std::isfinite(value.a) || !std::isfinite(value.b);
                }))
                throw std::runtime_error("invalid staged modifier data");
            auto& matches = by_hash[spec.hash];
            auto index = occurrence[spec.hash]++;
            Modifier* target = nullptr;
            if (index < matches.size()) {
                target = matches[index];
                if (!owned.contains(target) && (visible.contains(target) || target->values.count || target->flags))
                    throw std::runtime_error("new file modifier conflicts with a runtime-created modifier");
            } else {
                target = static_cast<Modifier*>(functions.allocate(sizeof(Modifier), alignof(Modifier)));
                if (!target) throw std::bad_alloc();
                new_objects.push_back(target);
                *target = {};
                target->hash = spec.hash;
                matches.push_back(target);
                new_slots.push_back(target);
            }
            auto& change = change_for(target);
            change.expected_values.reserve(std::max(change.expected_values.size(), spec.values.size()));
            change.inactive = copy<ModifierValue>(spec.values);
            change.inactive_flags = spec.flags;
            new_lookup.push_back({spec.hash, 0, target});
        }
        for (const auto& entry : lookup)
            if (!positions.contains(entry.modifier)) new_lookup.push_back(entry);
        inactive_slots = copy<Modifier*>(new_slots);
        auto new_strengths = strengths_before;
        new_strengths.resize(new_slots.size(), 0);
        inactive_strengths = copy<float>(new_strengths);
        inactive_lookup = copy<Lookup>(new_lookup);
        if (inactive_lookup.count)
            functions.sort(inactive_lookup.data, inactive_lookup.data + inactive_lookup.count, inactive_lookup.count,
                           functions.less);
        auto shadow = *manager;
        shadow.modifiers = inactive_slots;
        shadow.lookup = inactive_lookup;
        for (std::size_t offset = 0; offset < ambient_types.size(); offset += 64) {
            auto row = ambient_types.data() + offset;
            AmbientChange entry{row};
            std::memcpy(&entry.hash, row + 36, 4);
            std::copy_n(row + 50, 10, entry.expected.begin());
            entry.inactive = entry.expected;
            entry.inactive[0] = entry.inactive[1] = 0;
            auto index = functions.find_index(&shadow, &entry.hash);
            if (index != -1) {
                if (index < 0 || index >= inactive_slots.count)
                    throw std::runtime_error("invalid staged ambient modifier index");
                auto target = inactive_slots.data[index];
                auto change = positions.find(target);
                auto values = checked(change == positions.end() ? target->values : changes[change->second].inactive);
                for (const auto& value : values)
                    if (value.variable == 400 || value.variable == 401) {
                        auto component = value.variable - 400;
                        entry.inactive[component] = 1;
                        std::memcpy(entry.inactive.data() + 2 + 4 * component, &value.a, 4);
                    }
            }
            ambient.push_back(entry);
        }
    }
    void swap() {
        CacheLock lock(cache_lock, functions);
        if (!manager->sorted || manager->modifiers != expected_slots || manager->strengths != expected_strengths ||
            manager->lookup != expected_lookup || manager->state != expected_remaps)
            throw std::runtime_error("native modifier arrays changed after staging");
        if (!applied && (!std::equal(slots_before.begin(), slots_before.end(), manager->modifiers.data) ||
                         !std::equal(strengths_before.begin(), strengths_before.end(), manager->strengths.data)))
            throw std::runtime_error("native modifier slots or strengths changed after staging");
        for (const auto& change : changes) {
            const auto& target = *change.target;
            if (target.values != change.expected || target.flags != change.expected_flags || target.hash != change.hash)
                throw std::runtime_error("native modifier changed after staging");
            auto values = checked(target.values);
            if (!std::equal(values.begin(), values.end(), change.expected_values.begin(), change.expected_values.end()))
                throw std::runtime_error("native modifier values changed after staging");
            if (target.cache) {
                if (target.cache_index < 0 || target.cache_index >= 6 ||
                    cache[target.cache_index].owner != change.target ||
                    target.cache != &cache[target.cache_index].map || cache[target.cache_index].references)
                    throw std::runtime_error("native modifier cache still has readers or inconsistent ownership");
            } else if (target.cache_index != -1)
                throw std::runtime_error("native modifier cache index is inconsistent");
            for (std::size_t i = 0; i < 6; ++i)
                if (cache[i].owner == change.target && target.cache != &cache[i].map)
                    throw std::runtime_error("native modifier cache owner is inconsistent");
        }
        for (const auto& entry : ambient) {
            std::uint32_t hash;
            std::memcpy(&hash, entry.row + 36, 4);
            if (hash != entry.hash || !std::equal(entry.expected.begin(), entry.expected.end(), entry.row + 50))
                throw std::runtime_error("native ambient modifier cache changed after staging");
        }
        // Leave the pool's map allocations intact; the next reader rebuilds them from the new values.
        for (auto& change : changes) {
            auto& target = *change.target;
            if (target.cache) cache[target.cache_index].owner = nullptr;
            target.cache = nullptr;
            target.cache_index = -1;
            std::swap(target.values, change.inactive);
            std::swap(target.flags, change.inactive_flags);
            change.expected = target.values;
            change.expected_flags = target.flags;
            change.expected_values.resize(target.values.count);
            if (target.values.count)
                std::copy_n(target.values.data, target.values.count, change.expected_values.begin());
        }
        std::swap(manager->modifiers, inactive_slots);
        std::swap(manager->strengths, inactive_strengths);
        std::swap(manager->lookup, inactive_lookup);
        expected_slots = manager->modifiers;
        expected_strengths = manager->strengths;
        expected_lookup = manager->lookup;
        for (auto& entry : ambient) {
            std::swap_ranges(entry.row + 50, entry.row + 60, entry.inactive.begin());
            std::copy_n(entry.row + 50, 10, entry.expected.begin());
        }
    }
};
NativeModifierChange::NativeModifierChange(void* manager, void* cache, void* cache_lock, ModifierFunctions functions,
                                           std::span<const ModifierSpec> current, std::span<const ModifierSpec> next,
                                           std::span<std::uint8_t> ambient_types)
    : state_(std::make_unique<State>()) {
    state_->manager = static_cast<ModifierManager*>(manager);
    state_->cache = static_cast<ModifierCache*>(cache);
    state_->cache_lock = cache_lock;
    state_->functions = functions;
    state_->prepare(current, next, ambient_types);
}
NativeModifierChange::~NativeModifierChange() = default;
void NativeModifierChange::commit() {
    if (state_->applied) throw std::runtime_error("native modifiers already committed");
    state_->swap();
    state_->applied = true;
}
void NativeModifierChange::rollback() {
    if (!state_->applied) return;
    state_->swap();
    state_->applied = false;
}
}  // namespace sandloader
