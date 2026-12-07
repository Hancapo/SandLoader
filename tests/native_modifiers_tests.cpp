#include "game/native_modifiers.cpp"
#include <iostream>
#include <cstdlib>
#include <map>
#include <fstream>
#include "nlohmann/json.hpp"
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace {
std::unordered_set<void*> allocations;
int budget = -1, locks = 0, sorts = 0;
void* allocate(std::size_t bytes, std::size_t) {
    if (budget == 0) return nullptr;
    if (budget > 0) --budget;
    auto pointer = std::malloc(bytes);
    if (pointer) allocations.insert(pointer);
    return pointer;
}
void release(void* pointer) {
    CHECK(allocations.erase(pointer) == 1);
    std::free(pointer);
}
void lock(void*) {
    CHECK(locks == 0);
    ++locks;
}
void unlock(void*) {
    CHECK(locks == 1);
    --locks;
}
bool less(const void* a, const void* b) {
    return static_cast<const sandloader::Lookup*>(a)->hash < static_cast<const sandloader::Lookup*>(b)->hash;
}
void sort(void* begin, void* end, std::int64_t count, sandloader::ModifierFunctions::Less compare) {
    auto first = static_cast<sandloader::Lookup*>(begin), last = static_cast<sandloader::Lookup*>(end);
    CHECK(last - first == count && compare == less);
    ++sorts;
    std::stable_sort(first, last, [&](const auto& a, const auto& b) { return compare(&a, &b); });
}
std::int32_t find_index(void* pointer, const std::uint32_t* input) {
    auto& manager = *static_cast<sandloader::ModifierManager*>(pointer);
    auto hash = *input;
    if (!hash) return -1;
    std::uint32_t remaps;
    std::memcpy(&remaps, manager.state.data() + 32, 4);
    CHECK(remaps <= 4);
    for (unsigned i = 0; i < remaps; ++i) {
        std::uint32_t from, to;
        std::memcpy(&from, manager.state.data() + 8 * i, 4);
        std::memcpy(&to, manager.state.data() + 8 * i + 4, 4);
        if (hash == from) {
            hash = to;
            break;
        }
    }
    for (const auto& entry : sandloader::checked(manager.lookup))
        if (entry.hash == hash) {
            for (unsigned i = 0; i < manager.modifiers.count; ++i)
                if (manager.modifiers.data[i] == entry.modifier) return i;
        }
    return -1;
}
const sandloader::ModifierFunctions functions{allocate, release, lock, unlock, sort, less, find_index};
template <class T>
sandloader::ModArray<T> array(const std::vector<T>& values) {
    if (values.empty()) return {};
    auto pointer = static_cast<T*>(allocate(values.size() * sizeof(T), alignof(T)));
    CHECK(pointer);
    std::copy(values.begin(), values.end(), pointer);
    auto count = static_cast<std::uint16_t>(values.size());
    return {pointer, count, count, 0};
}
sandloader::ModifierSpec spec(std::uint32_t hash, float value, std::uint32_t flags = 0) {
    return {hash, flags, {{1, value, 0}}};
}
struct Fixture {
    sandloader::ModifierManager manager;
    std::array<sandloader::ModifierCache, 6> cache{};
    std::vector<sandloader::ModifierSpec> current, next;
    Fixture()
        : Fixture({spec(10, 11, 1), spec(10, 22, 2), spec(20, 33, 3)},
                  {spec(10, 44, 4), spec(30, 66, 6), spec(10, 55, 5)}, true) {}
    Fixture(std::vector<sandloader::ModifierSpec> before, std::vector<sandloader::ModifierSpec> after, bool runtime)
        : current(std::move(before)), next(std::move(after)) {
        std::vector<sandloader::Modifier*> slots;
        auto initial = current;
        if (runtime) initial.push_back(spec(99, 77, 7));
        std::vector<sandloader::Lookup> lookup;
        for (const auto& entry : initial) {
            auto modifier = static_cast<sandloader::Modifier*>(allocate(sizeof(sandloader::Modifier), 8));
            CHECK(modifier);
            *modifier = {};
            modifier->hash = entry.hash;
            modifier->flags = entry.flags;
            modifier->values = array(entry.values);
            slots.push_back(modifier);
            lookup.push_back({entry.hash, 0, modifier});
        }
        manager.modifiers = array(slots);
        manager.lookup = array(lookup);
        manager.sorted = true;
        std::vector<float> strengths(slots.size(), 0);
        if (strengths.size() >= 4) {
            strengths[0] = .25f;
            strengths[1] = .5f;
            strengths[2] = .75f;
            strengths[3] = .9f;
        }
        manager.strengths = array(strengths);
        manager.prefix = 123;
        manager.state[0] = 42;
        cache[0].owner = slots[0];
        cache[0].map = array<sandloader::ModifierValue*>({slots[0]->values.data});
        slots[0]->cache = &cache[0].map;
        slots[0]->cache_index = 0;
    }
    ~Fixture() {
        for (auto modifier : sandloader::checked(manager.modifiers)) {
            if (modifier->values.capacity) release(modifier->values.data);
            release(modifier);
        }
        release(manager.modifiers.data);
        release(manager.lookup.data);
        release(manager.strengths.data);
        for (auto& entry : cache)
            if (entry.map.capacity) release(entry.map.data);
    }
    std::unique_ptr<sandloader::NativeModifierChange> prepare() {
        return std::make_unique<sandloader::NativeModifierChange>(&manager, cache.data(), nullptr, functions, current,
                                                                  next);
    }
    void unchanged() {
        CHECK(manager.modifiers.count == 4 && manager.strengths.count == 4 && manager.lookup.count == 4);
        CHECK(manager.modifiers.data[0]->values.data[0].a == 11 && manager.modifiers.data[1]->values.data[0].a == 22);
        CHECK(manager.modifiers.data[2]->values.data[0].a == 33 && manager.modifiers.data[3]->values.data[0].a == 77);
        CHECK(manager.prefix == 123 && manager.state[0] == 42 && locks == 0);
    }
};
void run() {
    {
        Fixture fixture;
        auto& manager = fixture.manager;
        auto slots = manager.modifiers.data;
        auto first = slots[0], second = slots[1], removed = slots[2], runtime = slots[3];
        auto original = first->values.data;
        {
            auto change = fixture.prepare();
            fixture.unchanged();
            fixture.cache[0].references = 1;
            bool refused = false;
            try {
                change->commit();
            } catch (...) { refused = true; }
            CHECK(refused && manager.modifiers.data == slots && fixture.cache[0].owner == first);
            fixture.unchanged();
            fixture.cache[0].references = 0;
            change->commit();
            CHECK(manager.modifiers.count == 5 && manager.modifiers.data[0] == first &&
                  manager.modifiers.data[1] == second);
            CHECK(manager.modifiers.data[2] == removed && manager.modifiers.data[3] == runtime);
            CHECK(first->values.data[0].a == 44 && second->values.data[0].a == 55 && removed->values.count == 0 &&
                  removed->flags == 0);
            CHECK(runtime->values.data[0].a == 77 && runtime->flags == 7);
            CHECK(manager.modifiers.data[4]->hash == 30 && manager.modifiers.data[4]->values.data[0].a == 66);
            CHECK(manager.strengths.count == 5 && manager.strengths.data[3] == .9f && manager.strengths.data[4] == 0);
            CHECK(manager.lookup.count == 4 && manager.lookup.data[0].modifier == first &&
                  manager.lookup.data[1].modifier == second);
            CHECK(std::none_of(manager.lookup.data, manager.lookup.data + 4,
                               [&](const auto& entry) { return entry.modifier == removed; }));
            CHECK(original[0].a == 11 && allocations.contains(original) && allocations.contains(slots));
            CHECK(!first->cache && first->cache_index == -1 && !fixture.cache[0].owner);
            refused = false;
            try {
                change->commit();
            } catch (...) { refused = true; }
            CHECK(refused);
            first->cache = &fixture.cache[0].map;
            first->cache_index = 0;
            fixture.cache[0].owner = first;
            fixture.cache[0].references = 1;
            refused = false;
            try {
                change->rollback();
            } catch (...) { refused = true; }
            CHECK(refused && first->values.data[0].a == 44);
            fixture.cache[0].references = 0;
            change->rollback();
            change->rollback();
            fixture.unchanged();
            CHECK(manager.modifiers.data == slots && first->values.data == original && !first->cache);
        }
        {
            auto change = fixture.prepare();
            change->commit();
        }
        CHECK(!allocations.contains(original) && !allocations.contains(slots));
        auto added = manager.modifiers.data[4];
        {
            sandloader::NativeModifierChange restore(&manager, fixture.cache.data(), nullptr, functions, fixture.next,
                                                     fixture.current);
            restore.commit();
        }
        CHECK(manager.modifiers.count == 5 && manager.modifiers.data[2] == removed && removed->values.data[0].a == 33);
        CHECK(manager.modifiers.data[4] == added && added->values.count == 0);
        CHECK(first->values.data[0].a == 11 && second->values.data[0].a == 22 && runtime->values.data[0].a == 77);
    }
    CHECK(allocations.empty());
    {
        Fixture fixture;
        auto second = fixture.manager.modifiers.data[1];
        auto saved = second->values;
        second->values = fixture.manager.modifiers.data[0]->values;
        fixture.current[1].values = fixture.current[0].values;
        bool refused = false;
        try {
            fixture.prepare();
        } catch (...) { refused = true; }
        second->values = saved;
        CHECK(refused && locks == 0);
    }
    CHECK(allocations.empty());
    for (int fail = 0; fail < 7; ++fail) {
        Fixture fixture;
        auto original_count = allocations.size();
        budget = fail;
        bool refused = false;
        try {
            fixture.prepare();
        } catch (const std::bad_alloc&) { refused = true; }
        budget = -1;
        CHECK(refused && allocations.size() == original_count);
        fixture.unchanged();
    }
    CHECK(allocations.empty());
    {
        Fixture fixture;
        auto change = fixture.prepare();
        fixture.manager.modifiers.data[0]->flags = 123;
        bool refused = false;
        try {
            change->commit();
        } catch (...) { refused = true; }
        CHECK(refused && locks == 0);
        fixture.manager.modifiers.data[0]->flags = 1;
        fixture.unchanged();
        fixture.manager.modifiers.data[0]->values.data[0].a = 123;
        refused = false;
        try {
            change->commit();
        } catch (...) { refused = true; }
        CHECK(refused && locks == 0);
        fixture.manager.modifiers.data[0]->values.data[0].a = 11;
        auto original_count = allocations.size();
        fixture.next.push_back(spec(99, 123));
        refused = false;
        try {
            fixture.prepare();
        } catch (...) { refused = true; }
        CHECK(refused && allocations.size() == original_count);
        fixture.unchanged();
    }
    CHECK(allocations.empty() && locks == 0 && sorts > 0);
    {
        Fixture fixture;
        fixture.next[0].values.push_back({400, .4f, 0});
        fixture.next[0].values.push_back({401, .8f, 0});
        fixture.next[1].values.push_back({400, .6f, 0});
        std::uint32_t alias = 777, destination = 30, count = 1;
        std::memcpy(fixture.manager.state.data(), &alias, 4);
        std::memcpy(fixture.manager.state.data() + 4, &destination, 4);
        std::memcpy(fixture.manager.state.data() + 32, &count, 4);
        std::array<std::uint8_t, 64 * 3> ambient;
        ambient.fill(9);
        std::uint32_t hashes[]{10, 20, 777};
        for (unsigned i = 0; i < 3; ++i) {
            std::memcpy(ambient.data() + 64 * i + 36, hashes + i, 4);
            ambient[64 * i + 50] = ambient[64 * i + 51] = 1;
        }
        auto before = ambient;
        sandloader::NativeModifierChange change(&fixture.manager, fixture.cache.data(), nullptr, functions,
                                                fixture.current, fixture.next, ambient);
        ambient[36] ^= 1;
        bool refused = false;
        try {
            change.commit();
        } catch (...) { refused = true; }
        CHECK(refused && fixture.manager.modifiers.count == 4);
        ambient = before;
        change.commit();
        float natural, artificial;
        std::memcpy(&natural, ambient.data() + 52, 4);
        std::memcpy(&artificial, ambient.data() + 56, 4);
        CHECK(ambient[50] == 1 && ambient[51] == 1 && natural == .4f && artificial == .8f);
        CHECK(ambient[64 + 50] == 0 && ambient[64 + 51] == 0);
        std::memcpy(&natural, ambient.data() + 128 + 52, 4);
        CHECK(ambient[128 + 50] == 1 && ambient[128 + 51] == 0 && natural == .6f);
        change.rollback();
        CHECK(ambient == before && fixture.manager.modifiers.count == 4);
    }
    CHECK(allocations.empty());
}
void installed_catalog(const char* path) {
    std::ifstream input(path);
    auto document = nlohmann::json::parse(input);
    auto read = [](const auto& entries) {
        std::vector<sandloader::ModifierSpec> specs;
        for (const auto& entry : entries) {
            sandloader::ModifierSpec value{
                entry.at("hash").template get<std::uint32_t>(), entry.at("flags").template get<std::uint32_t>(), {}};
            for (const auto& item : entry.at("values"))
                value.values.push_back({item.at("variable").template get<std::uint32_t>(),
                                        item.at("a").template get<float>(), item.at("b").template get<float>()});
            specs.push_back(std::move(value));
        }
        return specs;
    };
    {
        Fixture fixture(read(document.at("current")), read(document.at("next")), false);
        CHECK(fixture.current.size() == 1105 && fixture.next.size() == 1099);
        auto& manager = fixture.manager;
        std::vector<sandloader::Modifier*> original(manager.modifiers.data,
                                                    manager.modifiers.data + manager.modifiers.count);
        auto verify = [&](const auto& specs) {
            CHECK(manager.lookup.count == specs.size());
            std::unordered_map<std::uint32_t, std::vector<sandloader::Modifier*>> by_hash;
            for (auto modifier : sandloader::checked(manager.modifiers)) by_hash[modifier->hash].push_back(modifier);
            std::unordered_map<std::uint32_t, std::size_t> used;
            std::unordered_set<sandloader::Modifier*> active;
            for (const auto& entry : specs) {
                auto target = by_hash.at(entry.hash).at(used[entry.hash]++);
                CHECK(target->flags == entry.flags &&
                      std::equal(entry.values.begin(), entry.values.end(), target->values.data,
                                 target->values.data + target->values.count));
                active.insert(target);
            }
            for (const auto& entry : sandloader::checked(manager.lookup)) CHECK(active.contains(entry.modifier));
            for (auto modifier : sandloader::checked(manager.modifiers))
                if (!active.contains(modifier)) CHECK(!modifier->values.count && !modifier->flags);
            CHECK(std::equal(original.begin(), original.end(), manager.modifiers.data));
        };
        {
            auto change = fixture.prepare();
            change->commit();
        }
        verify(fixture.next);
        auto expanded = manager.modifiers.count;
        CHECK(expanded == 1112);
        {
            sandloader::NativeModifierChange restore(&manager, fixture.cache.data(), nullptr, functions, fixture.next,
                                                     fixture.current);
            restore.commit();
        }
        verify(fixture.current);
        CHECK(manager.modifiers.count == expanded);
        std::cout << "Installed 1105/1099 modifier catalogs round-trip through 1112 stable slots without shifting an "
                     "original ID\n";
    }
    CHECK(allocations.empty());
}
}  // namespace
int main(int argc, char** argv) {
    try {
        run();
        if (argc > 1) installed_catalog(argv[1]);
        std::cout << "Modifier IDs, duplicates, removal, resurrection, cache readers, rollback and allocation cleanup "
                     "passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
