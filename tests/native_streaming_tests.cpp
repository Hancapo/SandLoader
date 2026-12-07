#include "game/native_streaming.cpp"
#include <array>
#include <cstring>
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace {
struct Resource {
    int refs = 0;
    bool resident = false;
} resources[4];
void type_release() {
    alignas(8) std::array<std::uint8_t, 32> entry{};
    int contents = 0;
    sandloader::MapTypeBinding binding{10, 123, 4, entry.data()};
    sandloader::StreamingState state{0x10005, 1, 1, true};
    auto reset = [&] {
        state = {0x10005, 1, 1, true};
        *reinterpret_cast<void**>(entry.data()) = &contents;
    };
    reset();
    unsigned dropped = 0, restored = 0, removed = 0;
    bool complete = true, fail = false;
    auto release = [&] {
        return sandloader::release_map_type(
            binding, [&] { return state; },
            [&](bool add) {
                if (add) {
                    ++restored;
                    ++state.references;
                } else {
                    ++dropped;
                    --state.references;
                }
            },
            [&] {
                ++removed;
                CHECK(state.references == 0);
                if (fail) throw std::runtime_error("native removal failed");
                if (complete) {
                    state.flags = 0;
                    state.resident = false;
                    *reinterpret_cast<void**>(entry.data()) = nullptr;
                }
            });
    };
    CHECK(release() && state.unloaded() && dropped == 1 && !restored && removed == 1);
    CHECK(release() && dropped == 1 && removed == 1);
    reset();
    state.references = 2;
    CHECK(!release() && dropped == 1);
    state.references = 1;
    for (unsigned flags : {2u, 3u, 5u, 0x10001u, 0x20001u, 0x80001u}) {
        state.flags = flags;
        CHECK(!release() && dropped == 1);
    }
    state.flags = 1;
    complete = false;
    CHECK(!release() && state.references == 1 && dropped == 2 && restored == 1 && removed == 2);
    complete = true;
    CHECK(release() && dropped == 3 && restored == 1);
    reset();
    fail = true;
    bool rejected = false;
    try {
        release();
    } catch (...) { rejected = true; }
    CHECK(rejected && state.references == 1 && restored == 2);
    fail = false;
    CHECK(release() && state.unloaded());
    reset();
    auto invalid = [&] {
        auto before = dropped;
        bool rejected = false;
        try {
            release();
        } catch (...) { rejected = true; }
        CHECK(rejected && dropped == before && state.references == 1);
    };
    binding.flags = 0;
    invalid();
    binding.flags = 4;
    *reinterpret_cast<std::uint16_t*>(entry.data() + 18) = 1;
    invalid();
    *reinterpret_cast<std::uint16_t*>(entry.data() + 18) = 0;
    state.handle = 0;
    invalid();
    state.handle = UINT32_MAX;
    invalid();
    state.handle = 0x10005;
    state.references = 0;
    rejected = false;
    auto before = dropped;
    try {
        release();
    } catch (...) { rejected = true; }
    CHECK(rejected && dropped == before && !state.references);
    reset();
    *reinterpret_cast<void**>(entry.data()) = nullptr;
    invalid();
}
void file_lookup() {
    std::array<std::uint8_t, 160> module{};
    std::array<std::uintptr_t, 9> vtable{};
    *reinterpret_cast<std::uintptr_t**>(module.data()) = vtable.data();
    *reinterpret_cast<unsigned*>(module.data() + 8) = 20;
    vtable[8] = reinterpret_cast<std::uintptr_t>(+[](void*, int* result, const char* name) -> int* {
        *result = std::string_view(name) == "folder/test" ? 3 : -1;
        return result;
    });
    auto find = [&](const char* extension) -> std::uint8_t* {
        return std::string_view(extension) == "ydr" ? module.data() : nullptr;
    };
    auto lookup = [&](std::string_view path) {
        return sandloader::find_streaming_file(path, 30, 1, UINTPTR_MAX, find);
    };
    auto found = lookup("folder/test.ydr");
    CHECK(found.supported && found.index == 23);
    auto missing = lookup("folder/missing.ydr");
    CHECK(missing.supported && missing.index == UINT32_MAX);
    CHECK(!lookup("readme.txt").supported && !lookup("readme").supported);
    bool rejected = false;
    try {
        lookup(std::string_view("a\0b.ydr", 7));
    } catch (...) { rejected = true; }
    CHECK(rejected);
    *reinterpret_cast<unsigned*>(module.data() + 8) = UINT32_MAX;
    rejected = false;
    try {
        lookup("folder/test.ydr");
    } catch (...) { rejected = true; }
    CHECK(rejected);
    *reinterpret_cast<unsigned*>(module.data() + 8) = 29;
    rejected = false;
    try {
        lookup("folder/test.ydr");
    } catch (...) { rejected = true; }
    CHECK(rejected);
}
unsigned calls = 0;
bool clear_object = true, finish_loading = true;
int get_refs(void*, unsigned index) {
    CHECK(index < 4);
    return resources[index].refs;
}
void* get_ptr(void*, unsigned index) {
    CHECK(index < 4);
    return resources[index].resident ? &resources[index] : nullptr;
}
void remove(void* pointer, unsigned index) {
    ++calls;
    auto entries = *static_cast<sandloader::StreamEntry**>(pointer);
    if (finish_loading) entries[index].flags &= ~3u;
    if (clear_object && finish_loading) resources[index - 10].resident = false;
}
void archetypes() {
    alignas(16) std::array<std::array<std::uint8_t, 112>, 3> records{};
    std::array<std::uint8_t*, 3> pool{records[0].data(), records[1].data(), records[2].data()};
    std::array<unsigned, 1> valid{7};
    sandloader::ArchetypeNode streamed{12, 0x10070001, nullptr}, foreign{14, 0x00080002, &streamed},
        permanent{10, 0x00070000, &foreign};
    std::array<const sandloader::ArchetypeNode*, 2> buckets{&permanent, nullptr};
    *reinterpret_cast<unsigned*>(records[0].data() + 24) = 10;
    *reinterpret_cast<unsigned*>(records[1].data() + 24) = 12;
    *reinterpret_cast<std::uint16_t*>(records[1].data() + 108) = 1;
    records[1][83] = 0x80;
    auto read = [&](unsigned owner = 7) {
        return sandloader::archetype_bindings(buckets,
                                              {reinterpret_cast<const std::uint8_t*>(pool.data()), sizeof(pool)},
                                              sizeof(void*), valid, static_cast<std::uint16_t>(owner));
    };
    auto bindings = read();
    CHECK(bindings.size() == 2);
    CHECK(bindings[0].name == 10 && bindings[0].model_index == 0 && !bindings[0].streamed &&
          bindings[0].object == pool[0]);
    CHECK(bindings[1].name == 12 && bindings[1].model_index == 1 && bindings[1].streamed &&
          bindings[1].object == pool[1]);
    CHECK(read(9).empty());
    auto rejected = [&] {
        try {
            read();
            return false;
        } catch (const std::exception&) { return true; }
    };
    valid[0] = 1;
    CHECK(rejected());
    valid[0] = 7;
    records[1][83] = 0;
    CHECK(rejected());
    records[1][83] = 0x80;
    *reinterpret_cast<unsigned*>(records[0].data() + 24) = 999;
    CHECK(rejected());
    *reinterpret_cast<unsigned*>(records[0].data() + 24) = 10;
    streamed.next = &permanent;
    CHECK(rejected());
    streamed.next = nullptr;
    sandloader::ArchetypeNode shadow{10, 0x00080002, &permanent};
    buckets[0] = &shadow;
    CHECK(rejected());
    buckets[0] = &permanent;
    streamed.model = 0x10070003;
    CHECK(rejected());
    streamed.model = 0x10070001;
    pool[0] = nullptr;
    CHECK(rejected());
    pool[0] = records[0].data();
    bool invalid_owner = false;
    try {
        read(4096);
    } catch (const std::exception&) { invalid_owner = true; }
    CHECK(invalid_owner);
}
void run() {
    archetypes();
    {
        alignas(8) std::array<std::uint8_t, 88> type_module{};
        alignas(8) std::array<std::uint8_t, 64> pool{};
        std::array<std::uint8_t, 2> valid{0, 0};
        *reinterpret_cast<unsigned*>(type_module.data() + 8) = 100;
        *reinterpret_cast<std::uint8_t**>(type_module.data() + 64) = pool.data();
        *reinterpret_cast<std::uint8_t**>(type_module.data() + 72) = valid.data();
        *reinterpret_cast<unsigned*>(type_module.data() + 80) = 2;
        *reinterpret_cast<unsigned*>(type_module.data() + 84) = 32;
        *reinterpret_cast<unsigned*>(pool.data() + 32 + 12) = 123;
        *reinterpret_cast<std::uint16_t*>(pool.data() + 32 + 16) = 0x204;
        auto binding = sandloader::map_type_binding(type_module.data(), 1);
        CHECK(binding.streaming_index == 101 && binding.name == 123 && binding.flags == 0x204 &&
              binding.entry == pool.data() + 32);
        auto rejects = [&](unsigned owner) {
            try {
                sandloader::map_type_binding(type_module.data(), owner);
                return false;
            } catch (const std::exception&) { return true; }
        };
        CHECK(rejects(2) && rejects(4096));
        valid[1] = 0x80;
        CHECK(rejects(1));
        valid[1] = 0;
        *reinterpret_cast<unsigned*>(type_module.data() + 84) = 16;
        CHECK(rejects(1));
        *reinterpret_cast<unsigned*>(type_module.data() + 84) = 32;
        *reinterpret_cast<unsigned*>(type_module.data() + 8) = UINT32_MAX;
        CHECK(rejects(1));
    }
    std::array<std::uintptr_t, 26> vtable{};
    vtable[14] = reinterpret_cast<std::uintptr_t>(&get_ptr);
    vtable[25] = reinterpret_cast<std::uintptr_t>(&get_refs);
    alignas(8) std::array<std::uint8_t, 24> module{};
    *reinterpret_cast<void***>(module.data()) = reinterpret_cast<void**>(vtable.data());
    *reinterpret_cast<unsigned*>(module.data() + 8) = 10;
    std::array<sandloader::StreamEntry, 14> entries{};
    sandloader::ModuleRange range{module.data(), 14, 0};
    alignas(8) std::array<std::uint8_t, 480> manager{};
    *reinterpret_cast<sandloader::StreamEntry**>(manager.data()) = entries.data();
    *reinterpret_cast<unsigned*>(manager.data() + 16) = static_cast<unsigned>(entries.size());
    *reinterpret_cast<unsigned*>(manager.data() + 472) = UINT32_MAX;
    *reinterpret_cast<sandloader::ModuleRange**>(manager.data() + 416) = &range;
    *reinterpret_cast<std::uint16_t*>(manager.data() + 424) = 1;
    auto inspect = [&](unsigned index) { return sandloader::inspect_streaming(manager.data(), index, 0, UINTPTR_MAX); };
    auto drain = [&](std::initializer_list<unsigned> ids) {
        return sandloader::drain_streaming(manager.data(), {ids.begin(), ids.size()}, 0, UINTPTR_MAX, remove);
    };
    CHECK(inspect(10).unloaded() && drain({10}) && !calls);
    entries[10].flags = 4;
    CHECK(!drain({10}) && !calls);
    entries[10].flags = 0x10000;
    CHECK(!drain({10}) && !calls);
    for (unsigned status = 0; status < 4; ++status) {
        entries[10].flags = 0x20000 | status;
        CHECK(!drain({10}) && !calls);
        entries[10].flags = 0x80000 | status;
        CHECK(!drain({10}) && !calls);
    }
    entries[10] = {0x12340001, 1};
    resources[0] = {2, true};
    CHECK(!drain({10}) && !calls && inspect(10).handle == 0x12340001);
    resources[0].refs = 0;
    entries[10].flags = 5;
    CHECK(!drain({10}) && !calls);  // Internal streamer references are independent of module refs.
    entries[10].flags = 0x10001;
    CHECK(!drain({10}) && !calls);  // A request still owns DONTDELETE.
    entries[10].flags = 0x40000003;
    finish_loading = false;
    CHECK(!drain({10}) && calls == 1 && !inspect(10).unloaded());
    finish_loading = true;
    clear_object = false;
    CHECK(!drain({10}) && calls == 2 && (entries[10].flags & 3) == 0);
    CHECK(!drain({10}) && calls == 2);  // Never destroy a stale object twice after status was cleared.
    resources[0].resident = false;
    CHECK(drain({10}) && calls == 2);
    clear_object = true;
    entries[11].flags = 1;
    resources[1] = {0, true};
    CHECK(drain({10, 11}) && calls == 3 && inspect(11).unloaded());
    entries[12].flags = 1;
    resources[2] = {0, true};
    bool rejected = false;
    try {
        drain({12, 14});
    } catch (...) { rejected = true; }
    CHECK(rejected && resources[2].resident && calls == 3);  // Validate the full batch before removal.
    resources[0].refs = -1;
    rejected = false;
    try {
        inspect(10);
    } catch (...) { rejected = true; }
    CHECK(rejected);
    resources[0].refs = 0;
    rejected = false;
    try {
        inspect(9);
    } catch (...) { rejected = true; }
    CHECK(rejected);
    auto malformed =
        std::array{sandloader::ModuleRange{module.data(), 14, 0}, sandloader::ModuleRange{module.data(), 13, 0}};
    *reinterpret_cast<sandloader::ModuleRange**>(manager.data() + 416) = malformed.data();
    *reinterpret_cast<std::uint16_t*>(manager.data() + 424) = 2;
    rejected = false;
    try {
        inspect(10);
    } catch (...) { rejected = true; }
    CHECK(rejected);
    *reinterpret_cast<sandloader::ModuleRange**>(manager.data() + 416) = &range;
    *reinterpret_cast<std::uint16_t*>(manager.data() + 424) = 1;
    rejected = false;
    try {
        sandloader::inspect_streaming(manager.data(), 10, 1, 2);
    } catch (...) { rejected = true; }
    CHECK(rejected);
    entries = {};
    std::array<std::uint8_t, 3 * 104> archives{};
    entries[10].handle = 0x00010005;
    entries[11].handle = 0x80000002;
    entries[12].handle = 0x00020009;
    entries[13].handle = UINT32_MAX;
    unsigned indirect_handle = 0x00010007;
    std::memcpy(archives.data() + 2 * 104 + 88, &indirect_handle, 4);
    auto selected = sandloader::archive_entries(manager.data(), archives, 1);
    CHECK((selected == std::vector<unsigned>{10, 11}));
    *reinterpret_cast<unsigned*>(manager.data() + 472) = 11;
    CHECK((sandloader::archive_entries(manager.data(), archives, 1) == std::vector<unsigned>{10}));
    CHECK(sandloader::archive_entries(manager.data(), archives, 0).empty());
    rejected = false;
    try {
        sandloader::archive_entries(manager.data(), archives, 3);
    } catch (...) { rejected = true; }
    CHECK(rejected);
    entries[10].handle = 0x80000003;
    rejected = false;
    try {
        sandloader::archive_entries(manager.data(), archives, 1);
    } catch (...) { rejected = true; }
    CHECK(rejected);
}
}  // namespace
int main() {
    try {
        run();
        file_lookup();
        type_release();
        std::cout << "Streaming drain, type ownership release, registered filename lookup and archive membership tests "
                     "passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
