#include "game/native_archetypes.cpp"
#include <iostream>
#include <thread>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace {
int node_budget = -1;
void* allocate(void* p, std::size_t size) {
    auto& pool = *static_cast<sandloader::ModelPool*>(p);
    CHECK(size == 8 && pool.free_count && pool.free);
    auto result = pool.free;
    pool.free = *static_cast<void**>(result);
    --pool.free_count;
    return result;
}
void release(void* p, void* slot) {
    auto& pool = *static_cast<sandloader::ModelPool*>(p);
    *static_cast<void**>(slot) = pool.free;
    pool.free = slot;
    ++pool.free_count;
}
sandloader::ModelNode* insert(sandloader::ModelMap* map, const unsigned* hash, const unsigned* model) {
    if (node_budget == 0) throw std::bad_alloc();
    if (node_budget > 0) --node_budget;
    auto node = map->pool->free;
    CHECK(node);
    map->pool->free = *reinterpret_cast<sandloader::ModelNode**>(node);
    ++map->pool->used;
    *node = {*hash, *model, map->buckets[*hash % map->size]};
    map->buckets[*hash % map->size] = node;
    ++map->count;
    return node;
}
struct Fixture {
    alignas(16) std::array<std::array<std::uint8_t, 176>, 12> objects{};
    std::array<std::uint8_t*, 8> slots{};
    std::array<sandloader::ModelNode, 16> nodes{};
    std::array<sandloader::ModelNode*, 4> buckets{};
    unsigned bits = 7;
    sandloader::ModelNodePool node_pool{nullptr, 3, 0, nullptr};
    sandloader::ModelMap map{buckets.data(), 4, 3, 0, &node_pool, 0};
    sandloader::ModelPool pool{nullptr, reinterpret_cast<std::uint8_t*>(slots.data()), 8, 0, 5, 8, nullptr};
    std::array<sandloader::ArchetypeBinding, 2> before;
    Fixture() : before{{{4, 0, false, objects[0].data()}, {8, 1, false, objects[1].data()}}} {
        for (unsigned i = 0; i < 3; ++i) {
            slots[i] = objects[i].data();
            *reinterpret_cast<unsigned*>(objects[i].data() + 24) = 4 * (i + 1);
            *reinterpret_cast<std::uint16_t*>(objects[i].data() + 108) = static_cast<std::uint16_t>(i);
        }
        nodes[0] = {4, 0x70000, &nodes[1]};
        nodes[1] = {8, 0x70001, &nodes[2]};
        nodes[2] = {12, 0x80002, nullptr};
        buckets[0] = &nodes[0];
        for (unsigned i = 3; i < nodes.size(); ++i)
            *reinterpret_cast<sandloader::ModelNode**>(&nodes[i]) = i + 1 < nodes.size() ? &nodes[i + 1] : nullptr;
        node_pool.free = &nodes[3];
        for (unsigned i = 3; i < slots.size(); ++i)
            slots[i] = i + 1 < slots.size() ? reinterpret_cast<std::uint8_t*>(&slots[i + 1]) : nullptr;
        pool.free = &slots[3];
    }
    auto change(std::span<const unsigned> names) {
        return std::make_unique<sandloader::RegistryChange>(
            map, pool, &bits, sandloader::ModelAllocators{allocate, release, insert}, 7, before, names);
    }
    std::uint8_t* fresh(unsigned object, unsigned hash) {
        *reinterpret_cast<unsigned*>(objects[object].data() + 24) = hash;
        return objects[object].data();
    }
    sandloader::ModelNode* find(unsigned hash) {
        for (auto node = buckets[hash % map.size]; node; node = node->next)
            if (node->hash == hash) return node;
        return nullptr;
    }
    void unchanged() {
        CHECK(map.count == 3 && bits == 7 && buckets[0] == &nodes[0] && nodes[0].next == &nodes[1] &&
              nodes[1].next == &nodes[2]);
        CHECK(slots[0] == objects[0].data() && slots[1] == objects[1].data() && slots[2] == objects[2].data());
    }
};
template <class F>
bool rejects(F f) {
    try {
        f();
        return false;
    } catch (const std::exception&) { return true; }
}
struct ArrayFixture;
ArrayFixture* array_fixture;
struct ArrayFixture {
    Fixture registry;
    sandloader::ModelArray header{registry.objects[0].data(), 2, 2, 0};
    alignas(16) std::array<std::uint8_t, 176 * 3> fresh{}, second{};
    std::uint8_t* next_storage = fresh.data();
    std::uint8_t* owned_storage = header.data;
    std::array<std::array<std::uint8_t, 144>, 3> definitions{};
    std::array<std::uint8_t*, 3> pointers{};
    std::vector<std::uint8_t*> shutdown, destroyed, released;
    unsigned forwarded = 0, registered = 0;
    std::array<int, 3> textures{5, 6, 7};
    int fail_at = -1;
    bool wrong_owner = false;
    bool unbound_texture = false, check_other_thread = false;
    ArrayFixture() {
        array_fixture = this;
        const unsigned names[]{4, 16, 20};
        for (unsigned i = 0; i < 3; ++i) {
            pointers[i] = definitions[i].data();
            std::memcpy(pointers[i] + 88, &names[i], 4);
        }
        sandloader::original_model_register = [](std::uint8_t*, unsigned, bool) -> unsigned {
            ++array_fixture->registered;
            return 42;
        };
        sandloader::original_model_unregister = [](std::uint8_t*) { ++array_fixture->forwarded; };
    }
    sandloader::ModelFunctions functions() {
        return {[](sandloader::ModelArray* a, int size) {
                    CHECK(size >= 0 && size <= 3);
                    a->data = size ? array_fixture->next_storage : nullptr;
                    a->capacity = static_cast<std::uint16_t>(size);
                    for (int i = 0; i < size; ++i) *reinterpret_cast<std::uint16_t*>(a->data + 176 * i + 108) = 0xffff;
                },
                [](std::uint8_t* object, unsigned owner, std::uint8_t* def, bool assets) {
                    CHECK(assets);
                    std::memcpy(object + 24, def + 88, 4);
                    auto slot =
                        sandloader::model_register_hook(object, owner + (array_fixture->wrong_owner ? 1 : 0), false);
                    if (!array_fixture->wrong_owner) CHECK(slot != 0xffff);
                    for (unsigned i = 0; i < 3; ++i)
                        if (def == array_fixture->pointers[i] && !array_fixture->unbound_texture)
                            array_fixture->textures[i] = 10 + i;
                    if (array_fixture->fail_at-- == 0) throw std::runtime_error("simulated initializer failure");
                },
                [](std::uint8_t* object) { array_fixture->shutdown.push_back(object); },
                [](std::uint8_t* object, int free) {
                    CHECK(!free);
                    array_fixture->destroyed.push_back(object);
                    if (*reinterpret_cast<std::uint16_t*>(object + 108) != 0xffff)
                        sandloader::model_unregister_hook(object);
                    sandloader::model_unregister_hook(array_fixture->registry.objects[2].data());
                    if (array_fixture->check_other_thread)
                        std::thread([object] { sandloader::model_unregister_hook(object); }).join();
                },
                [](void* p) { array_fixture->released.push_back(static_cast<std::uint8_t*>(p)); },
                [](std::uint8_t* def) -> int* {
                    for (unsigned i = 0; i < 3; ++i)
                        if (def == array_fixture->pointers[i]) return &array_fixture->textures[i];
                    throw std::runtime_error("unknown texture definition");
                }};
    }
};
void arrays() {
    const std::array<unsigned, 3> names{4, 16, 20};
    {
        ArrayFixture f;
        f.owned_storage = nullptr;
        {
            auto registry = f.registry.change(names);
            sandloader::ModelArrayChange change(f.header, *registry, 7, f.pointers, f.functions(), f.registry.before,
                                                f.owned_storage);
            change.commit();
        }
        CHECK(f.shutdown.size() == 2 && f.destroyed.size() == 2);
        CHECK(f.released.empty());  // The initial game-owned allocation must not reach the current allocator.
        CHECK(f.owned_storage == f.header.data && f.header.data == f.fresh.data());
    }
    {
        ArrayFixture f;
        f.owned_storage = nullptr;
        auto original = f.header.data;
        for (unsigned attempt = 0; attempt < 6; ++attempt) {
            auto previous = f.header.data, previous_owned = f.owned_storage;
            auto releases = f.released.size();
            bool rollback = attempt == 0 || attempt == 3;
            f.next_storage = previous == f.fresh.data() ? f.second.data() : f.fresh.data();
            std::vector<sandloader::ArchetypeBinding> baseline;
            for (unsigned i = 0; i < f.header.count; ++i) {
                auto object = f.header.data + 176 * i;
                baseline.push_back({*reinterpret_cast<unsigned*>(object + 24),
                                    *reinterpret_cast<std::uint16_t*>(object + 108), false, object});
            }
            {
                sandloader::RegistryChange registry(f.registry.map, f.registry.pool, &f.registry.bits,
                                                    {allocate, release, insert}, 7, baseline, names);
                sandloader::ModelArrayChange change(f.header, registry, 7, f.pointers, f.functions(), baseline,
                                                    f.owned_storage);
                change.commit();
                CHECK(f.owned_storage == f.next_storage);
                if (rollback) {
                    change.rollback();
                    CHECK(f.owned_storage == previous_owned && f.header.data == previous);
                }
            }
            CHECK(f.released.size() == releases + (rollback || previous_owned ? 1 : 0));
            if (rollback || previous_owned) CHECK(f.released.back() == (rollback ? f.next_storage : previous));
            CHECK(std::find(f.released.begin(), f.released.end(), original) == f.released.end());
            CHECK(f.owned_storage == (rollback ? previous_owned : f.next_storage));
        }
    }
    for (bool rollback : {false, true}) {
        ArrayFixture f;
        {
            auto registry = f.registry.change(names);
            sandloader::ModelArrayChange change(f.header, *registry, 7, f.pointers, f.functions(), f.registry.before,
                                                f.owned_storage);
            f.registry.unchanged();
            CHECK(f.header.data == f.registry.objects[0].data());
            CHECK((f.textures == std::array<int, 3>{5, 6, 7}));
            CHECK(f.registered == 0);
            change.commit();
            CHECK(f.header.data == f.fresh.data() && f.header.count == 3 && f.header.capacity == 3);
            CHECK(f.registry.slots[0] == f.fresh.data());
            CHECK((f.textures == std::array<int, 3>{10, 11, 12}));
            if (rollback) {
                change.rollback();
                f.registry.unchanged();
                CHECK(f.header.count == 2);
                CHECK((f.textures == std::array<int, 3>{5, 6, 7}));
            }
        }
        CHECK(f.released.size() == 1 && f.released[0] == (rollback ? f.fresh.data() : f.registry.objects[0].data()));
        CHECK(f.shutdown.size() == (rollback ? 3 : 2) && f.destroyed.size() == f.shutdown.size());
        CHECK(f.forwarded == f.destroyed.size());  // Only unrelated objects reach native unregistration.
        CHECK(!sandloader::active_model_registration && !sandloader::retiring_model);
    }
    for (bool borrowed : {false, true}) {
        ArrayFixture f;
        if (borrowed) f.owned_storage = nullptr;
        auto previous_owned = f.owned_storage;
        auto registry = f.registry.change(names);
        f.fail_at = 1;
        CHECK(rejects([&] {
            sandloader::ModelArrayChange c(f.header, *registry, 7, f.pointers, f.functions(), f.registry.before,
                                           f.owned_storage);
        }));
        f.registry.unchanged();
        CHECK(f.shutdown.size() == 2 && f.destroyed.size() == 3 && f.released.size() == 1);
        CHECK(f.released[0] == f.fresh.data() && f.owned_storage == previous_owned);
        CHECK((f.textures == std::array<int, 3>{5, 6, 7}));
        CHECK(!sandloader::active_model_registration && !sandloader::retiring_model);
    }
    {
        ArrayFixture f;
        auto registry = f.registry.change(names);
        f.wrong_owner = true;
        CHECK(rejects([&] {
            sandloader::ModelArrayChange c(f.header, *registry, 7, f.pointers, f.functions(), f.registry.before,
                                           f.owned_storage);
        }));
        CHECK(f.registered == 0 && f.released.size() == 1);
        f.registry.unchanged();
    }
    {
        ArrayFixture f;
        auto registry = f.registry.change(names);
        sandloader::ModelArrayChange c(f.header, *registry, 7, f.pointers, f.functions(), f.registry.before,
                                       f.owned_storage);
        ++f.header.count;
        CHECK(rejects([&] { c.commit(); }));
        f.registry.unchanged();
        --f.header.count;
        *reinterpret_cast<unsigned*>(f.registry.objects[0].data() + 16) = 1;
        CHECK(rejects([&] { c.commit(); }));
        f.registry.unchanged();
        *reinterpret_cast<unsigned*>(f.registry.objects[0].data() + 16) = 0;
        ++f.textures[0];
        CHECK(rejects([&] { c.commit(); }));
        f.registry.unchanged();
        --f.textures[0];
        c.commit();
        ++f.header.count;
        CHECK(rejects([&] { c.rollback(); }));
        --f.header.count;
        c.rollback();
        f.registry.unchanged();
    }
    {
        ArrayFixture f;
        auto registry = f.registry.change(names);
        auto incomplete = f.registry.before;
        incomplete[1].object = f.registry.objects[2].data();
        CHECK(rejects([&] {
            sandloader::ModelArrayChange c(f.header, *registry, 7, f.pointers, f.functions(), incomplete,
                                           f.owned_storage);
        }));
        CHECK(f.released.empty());
        f.registry.unchanged();
        CHECK(sandloader::model_register_hook(f.registry.objects[2].data(), 8, false) == 42 && f.registered == 1);
    }
    {
        ArrayFixture f;
        f.unbound_texture = true;
        f.textures.fill(-1);
        f.check_other_thread = true;
        {
            auto registry = f.registry.change(names);
            sandloader::ModelArrayChange c(f.header, *registry, 7, f.pointers, f.functions(), f.registry.before,
                                           f.owned_storage);
            c.commit();
            CHECK((f.textures == std::array<int, 3>{-1, -1, -1}));
            c.rollback();
            f.registry.unchanged();
        }
        CHECK(f.forwarded == 6 && f.destroyed.size() == 3);
    }
    {
        ArrayFixture f;
        {
            auto registry = f.registry.change({});
            sandloader::ModelArrayChange c(f.header, *registry, 7, {}, f.functions(), f.registry.before,
                                           f.owned_storage);
            c.commit();
            CHECK(!f.header.data && !f.header.count && !f.header.capacity);
            CHECK(!f.registry.find(4) && !f.registry.find(8) && f.registry.find(12));
        }
        CHECK(f.destroyed.size() == 2 && f.released.size() == 1 && f.registry.pool.free_count == 7);
    }
    {
        ArrayFixture f;
        auto registry = f.registry.change(names);
        f.header.capacity = 3;
        CHECK(rejects([&] {
            sandloader::ModelArrayChange c(f.header, *registry, 7, f.pointers, f.functions(), f.registry.before,
                                           f.owned_storage);
        }));
        CHECK(f.released.empty());
    }
    {
        ArrayFixture f;
        auto registry = f.registry.change(names);
        f.owned_storage = f.fresh.data();
        CHECK(rejects([&] {
            sandloader::ModelArrayChange c(f.header, *registry, 7, f.pointers, f.functions(), f.registry.before,
                                           f.owned_storage);
        }));
        CHECK(f.released.empty());
        f.registry.unchanged();
    }
}
void run() {
    const std::array<unsigned, 3> desired{4, 16, 20};
    {
        Fixture f;
        {
            auto c = f.change(desired);
            f.unchanged();
            CHECK(f.pool.free_count == 3 && f.node_pool.used == 5);
            CHECK(c->assign(4, f.fresh(3, 4)) == 0);
            auto a = c->assign(16, f.fresh(4, 16)), b = c->assign(20, f.fresh(5, 20));
            CHECK(a != b && a >= 3 && b >= 3);
            CHECK(rejects([&] { c->assign(4, f.objects[3].data()); }));
            c->commit();
            CHECK(f.map.count == 4 && !f.find(8) && f.find(12) == &f.nodes[2]);
            CHECK(f.find(4)->model == 0x70000 && f.slots[0] == f.objects[3].data() && !(f.bits & 2));
            CHECK((f.find(16)->model & 0xffff) == a && (f.find(20)->model & 0xffff) == b);
            CHECK(c->inactive_objects() == std::vector<std::uint8_t*>({f.objects[0].data(), f.objects[1].data()}));
            CHECK(rejects([&] { c->commit(); }));
            c->rollback();
            f.unchanged();
            CHECK(c->inactive_objects().size() == 3);
        }
        CHECK(f.pool.free_count == 5 && f.node_pool.used == 3);
        f.unchanged();
    }
    {
        Fixture f;
        {
            auto c = f.change(desired);
            c->assign(4, f.fresh(3, 4));
            c->assign(16, f.fresh(4, 16));
            c->assign(20, f.fresh(5, 20));
            c->commit();
        }
        CHECK(f.map.count == 4 && f.node_pool.used == 4 && f.pool.free_count == 4 && f.slots[0] == f.objects[3].data());
        CHECK(f.find(4) && f.find(16) && f.find(20) && !f.find(8) && f.find(12));
    }
    {
        Fixture f;
        node_budget = 1;
        CHECK(rejects([&] { f.change(desired); }));
        node_budget = -1;
        f.unchanged();
        CHECK(f.pool.free_count == 5 && f.node_pool.used == 3);
    }
    {
        Fixture f;
        const std::array<unsigned, 1> conflict{12};
        CHECK(rejects([&] { f.change(conflict); }));
        const std::array<unsigned, 2> duplicate{4, 4};
        CHECK(rejects([&] { f.change(duplicate); }));
        f.slots[3] = reinterpret_cast<std::uint8_t*>(&f.slots[3]);
        CHECK(rejects([&] { f.change(desired); }));
        f.unchanged();
        CHECK(f.pool.free_count == 5 && f.node_pool.used == 3);
    }
    {
        Fixture f;
        auto c = f.change(desired);
        CHECK(rejects([&] { c->commit(); }));
        f.unchanged();
        c->assign(4, f.fresh(3, 4));
        auto a = c->assign(16, f.fresh(4, 16));
        c->assign(20, f.fresh(5, 20));
        f.slots[a] = f.objects[2].data();
        CHECK(rejects([&] { c->commit(); }));
        f.unchanged();
        f.slots[a] = nullptr;
        ++f.map.count;
        CHECK(rejects([&] { c->commit(); }));
        --f.map.count;
        c->commit();
        f.slots[a] = f.objects[2].data();
        CHECK(rejects([&] { c->rollback(); }));
        CHECK(f.slots[0] == f.objects[3].data());
        f.slots[a] = f.objects[4].data();
        c->rollback();
        f.unchanged();
    }
    {
        Fixture f;
        unsigned object = 3;
        for (const auto& names : std::vector<std::vector<unsigned>>{{4, 16, 20}, {4, 8}, {4, 16, 20}}) {
            std::vector<sandloader::ArchetypeBinding> baseline;
            for (auto head : f.buckets)
                for (auto node = head; node; node = node->next)
                    if ((node->model >> 16) == 7) {
                        auto index = static_cast<std::uint16_t>(node->model);
                        baseline.push_back({node->hash, index, false, f.slots[index]});
                    }
            {
                sandloader::RegistryChange c(f.map, f.pool, &f.bits, {allocate, release, insert}, 7, baseline, names);
                for (auto hash : names) c.assign(hash, f.fresh(object++, hash));
                c.commit();
            }
            CHECK(f.find(4)->model == 0x70000 && f.find(12) == &f.nodes[2]);
            CHECK(f.map.count == names.size() + 1 && f.node_pool.used == f.map.count &&
                  f.pool.free_count == 8 - f.map.count);
            std::unordered_set<void*> free_slots;
            for (auto p = f.pool.free; p; p = *static_cast<void**>(p)) CHECK(free_slots.insert(p).second);
            CHECK(free_slots.size() == f.pool.free_count);
            for (auto name : names) CHECK(f.find(name));
        }
    }
    {
        Fixture f;
        unsigned claimed;
        {
            auto c = f.change(desired);
            c->assign(4, f.fresh(3, 4));
            claimed = c->assign(16, f.fresh(4, 16));
            c->assign(20, f.fresh(5, 20));
            f.slots[claimed] = f.objects[2].data();
            f.bits |= 1u << claimed;
            CHECK(rejects([&] { c->commit(); }));
        }
        CHECK(f.slots[claimed] == f.objects[2].data() && (f.bits & (1u << claimed)) && f.pool.free_count == 4);
    }
}
}  // namespace
int main() {
    try {
        run();
        arrays();
        std::cout << "Cloud registry and factory staging, stable IDs, rollback, cleanup isolation and allocation "
                     "failures passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
