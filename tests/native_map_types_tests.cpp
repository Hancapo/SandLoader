#include "game/native_map_types.cpp"
#include <iostream>
#include <thread>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace {
std::vector<std::uint8_t> image(0x262c700);
struct Fixture;
Fixture* fixture;
struct Fixture {
    alignas(16) std::array<std::uint8_t, 80> root{};
    std::array<sandloader::CloudDefinition, 2> definitions{};
    std::array<std::uint8_t*, 2> pointers{};
    alignas(8) std::array<std::uint8_t, 32> entry{};
    alignas(8) std::array<std::uint8_t, 192> module{};
    alignas(8) std::array<std::uint8_t, 40> contents{};
    sandloader::TypeLoadInstance load{};
    unsigned releases = 0, creates = 0, sets = 0, refs = 0, forwards = 0;
    bool force = false;
    bool inspect_during_unload = false;
    std::vector<int> order;
    Fixture() {
        fixture = this;
        *reinterpret_cast<std::uint8_t**>(root.data()) = image.data() + 0x262c660;
        *reinterpret_cast<unsigned*>(root.data() + 40) = 123;
        for (unsigned i = 0; i < 2; ++i) {
            pointers[i] = definitions[i].bytes.data();
            *reinterpret_cast<std::uint8_t**>(pointers[i]) = image.data() + 0x262afb0;
            *reinterpret_cast<unsigned*>(pointers[i] + 88) = 10 + i;
            *reinterpret_cast<float*>(pointers[i] + 8) = 100.f + i;
        }
        *reinterpret_cast<std::uint8_t***>(root.data() + 24) = pointers.data();
        *reinterpret_cast<std::uint16_t*>(root.data() + 32) = 2;
        *reinterpret_cast<std::uint16_t*>(root.data() + 34) = 2;
        *reinterpret_cast<unsigned*>(entry.data() + 12) = 123;
        *reinterpret_cast<std::uint16_t*>(entry.data() + 16) = 0x8044;
        load = {root.data(), definitions.data(), 3, 1, {}};
        sandloader::original_finish_type = [](std::uint8_t*, unsigned,
                                              sandloader::TypeLoadInstance*) -> std::uintptr_t {
            ++fixture->forwards;
            return 1234;
        };
    }
    sandloader::TypeFunctions functions() {
        return {[]() -> std::uint8_t* {
                    ++fixture->creates;
                    fixture->order.push_back(1);
                    return fixture->contents.data();
                },
                [](std::uint8_t* loader, sandloader::TypeLoadInstance* instance, void*, bool force) {
                    CHECK(loader == fixture->module.data() + 160);
                    ++fixture->releases;
                    fixture->force = force;
                    fixture->order.push_back(3);
                    if (fixture->inspect_during_unload) {
                        auto capture = sandloader::active_type_capture.load();
                        CHECK(capture);
                        std::thread([capture] {
                            CHECK(!capture->finished());
                            CHECK(reject_pending(capture));
                        }).join();
                    }
                    instance->root = nullptr;
                    instance->state = 0;
                    fixture->definitions[0].bytes.fill(0xcd);  // Simulate the source resource being destroyed.
                },
                [](std::uint8_t* module, unsigned owner, std::uint8_t* contents) {
                    CHECK(module == fixture->module.data() && owner == 7 && contents == fixture->contents.data());
                    CHECK(*reinterpret_cast<unsigned*>(contents + 8) == 123);
                    ++fixture->sets;
                    fixture->order.push_back(2);
                    *reinterpret_cast<std::uint8_t**>(fixture->entry.data()) = contents;
                },
                [](std::uint8_t* module, unsigned owner, int kind) -> std::uintptr_t {
                    CHECK(module == fixture->module.data() && owner == 7 && kind == 2);
                    ++fixture->refs;
                    fixture->order.push_back(4);
                    return reinterpret_cast<std::uintptr_t>(fixture->entry.data());
                }};
    }
    static bool reject_pending(const std::shared_ptr<sandloader::TypeCapture>& capture) {
        try {
            capture->take();
            return false;
        } catch (const std::exception&) { return true; }
    }
    auto request() {
        return std::make_shared<sandloader::TypeCapture>(image.data(), module.data(), 7, entry.data(), functions());
    }
};
template <class F>
bool rejects(F f) {
    try {
        f();
        return false;
    } catch (const std::exception&) { return true; }
}
void requests() {
    sandloader::StreamingState state{0x10001, 0, 0, false};
    bool requested = false, accept = true, drained = true;
    unsigned requests = 0, clears = 0, releases = 0, drains = 0;
    auto start = [&] {
        sandloader::request_type(requested, state, [&] {
            ++requests;
            state.flags = 0x10002;
            return accept;
        });
    };
    auto cancel = [&] {
        return sandloader::cancel_type(
            requested, [&] { return state; },
            [&] {
                ++clears;
                state.flags &= ~0x10000u;
            },
            [&] {
                ++releases;
                if (drained) state = {0x10001, 0, 0, false};
                return drained;
            },
            [&] {
                ++drains;
                if (drained) state = {0x10001, 0, 0, false};
                return drained;
            });
    };
    CHECK(cancel() && !clears && !releases && !drains);
    start();
    start();
    CHECK(requested && requests == 1);
    drained = false;
    CHECK(!cancel() && requested && drains == 1 && !releases);
    drained = true;
    CHECK(cancel() && !requested && drains == 2);
    start();
    state = {0x10001, 0x10001, 1, true};
    drained = false;
    CHECK(!cancel() && requested && releases == 1);
    drained = true;
    CHECK(cancel() && !requested && releases == 2);
    accept = false;
    CHECK(rejects(start) && requested);  // A rejected request can have queued its parent archive.
    CHECK(cancel() && !requested);
    auto count = requests;
    state = {0x10001, 1, 1, true};
    CHECK(rejects(start) && !requested && requests == count);
    state = {0, 0, 0, false};
    CHECK(rejects(start) && !requested && requests == count);
    state.handle = UINT32_MAX;
    CHECK(rejects(start) && !requested && requests == count);
    state = {0x10001, 0, 0, false};
    accept = true;
    start();
    CHECK(!sandloader::cancel_type(requested, [&] { return state; }, [] {}, [] { return true; }, [] { return true; }));
    CHECK(requested);  // A reported cancellation success is not proof that IO has retired.
    CHECK(rejects([&] {
              sandloader::cancel_type(
                  requested, [&] { return state; }, [] { throw std::runtime_error("clear failed"); },
                  [] { return true; }, [] { return true; });
          }) &&
          requested);
    CHECK(cancel() && !requested);
    CHECK(rejects([&] {
              sandloader::request_type(requested, state,
                                       []() -> bool { throw std::runtime_error("request failed after queuing work"); });
          }) &&
          requested);
    CHECK(cancel() && !requested);
}
void run() {
    {
        Fixture f;
        auto request = f.request();
        f.inspect_during_unload = true;
        CHECK(!request->finished());
        CHECK(rejects([&] { request->take(); }));
        sandloader::active_type_capture.store(request);
        CHECK(sandloader::finish_type_hook(f.module.data(), 8, &f.load) == 1234 && f.forwards == 1);
        CHECK(sandloader::finish_type_hook(f.root.data(), 7, &f.load) == 1234 && f.forwards == 2);
        CHECK(!request->finished() && !f.creates);
        CHECK(sandloader::finish_type_hook(f.module.data(), 7, &f.load) ==
              reinterpret_cast<std::uintptr_t>(f.entry.data()));
        CHECK(request->finished() && f.creates == 1 && f.sets == 1 && f.releases == 1 && f.refs == 1 && !f.force);
        CHECK((f.order == std::vector<int>{1, 2, 3, 4}));
        auto copy = request->take();
        CHECK(copy.size() == 2);
        CHECK(reinterpret_cast<std::uintptr_t>(copy[0].bytes.data()) % 16 == 0);
        CHECK(*reinterpret_cast<unsigned*>(copy[0].bytes.data() + 88) == 10);
        CHECK(*reinterpret_cast<float*>(copy[0].bytes.data() + 8) == 100.f);
        CHECK(rejects([&] { request->take(); }));
        CHECK(reinterpret_cast<sandloader::TypeLoadInstance*>(f.contents.data() + 16)->root == nullptr);
        sandloader::active_type_capture.store(nullptr);
    }
    for (unsigned mode = 0; mode < 6; ++mode) {
        Fixture f;
        f.load.state = static_cast<std::uint8_t>(mode);
        auto request = f.request();
        request->finish(&f.load);
        const unsigned expected[]{0x8004, 0x8004, 0x80e4, 0x80e4, 0x8024, 0x8024};
        CHECK(*reinterpret_cast<std::uint16_t*>(f.entry.data() + 16) == expected[mode]);
        CHECK(f.refs == 1 && f.releases == 1 && !f.force);
    }
    for (unsigned field : {16u, 56u, 72u}) {
        Fixture f;
        *reinterpret_cast<std::uint16_t*>(f.root.data() + field) = 1;
        auto request = f.request();
        request->finish(&f.load);
        CHECK(request->finished() && rejects([&] { request->take(); }));
        CHECK(f.creates == 1 && f.sets == 1 && f.releases == 1 && f.refs == 1);
    }
    {
        Fixture f;
        *reinterpret_cast<unsigned*>(f.pointers[1] + 96) = 1;
        auto request = f.request();
        request->finish(&f.load);
        CHECK(rejects([&] { request->take(); }) && f.releases == 1 && f.refs == 1);
    }
    {
        Fixture f;
        *reinterpret_cast<unsigned*>(f.pointers[1] + 88) = 10;
        auto request = f.request();
        request->finish(&f.load);
        CHECK(rejects([&] { request->take(); }) && f.releases == 1);
    }
    {
        Fixture f;
        *reinterpret_cast<std::uint16_t*>(f.root.data() + 34) = 1;
        auto request = f.request();
        request->finish(&f.load);
        CHECK(rejects([&] { request->take(); }) && f.releases == 1);
    }
    {
        Fixture f;
        *reinterpret_cast<std::uint8_t**>(f.root.data()) = image.data();
        auto request = f.request();
        request->finish(&f.load);
        CHECK(rejects([&] { request->take(); }) && f.releases == 1);
    }
    {
        Fixture f;
        f.load.root = nullptr;
        auto request = f.request();
        request->finish(&f.load);
        CHECK(rejects([&] { request->take(); }) && f.releases == 1 && f.refs == 1);
    }
    {
        Fixture f;
        *reinterpret_cast<unsigned*>(f.root.data() + 40) = 999;
        auto request = f.request();
        request->finish(&f.load);
        CHECK(rejects([&] { request->take(); }) && f.releases == 1 && f.refs == 1);
    }
    {
        Fixture f;
        *reinterpret_cast<std::uint16_t*>(f.root.data() + 32) = 0;
        auto request = f.request();
        request->finish(&f.load);
        CHECK(request->take().empty() && f.releases == 1);
    }
    {
        Fixture f;
        *reinterpret_cast<std::uint8_t**>(f.pointers[0] + 120) = f.root.data();
        *reinterpret_cast<std::uint16_t*>(f.pointers[0] + 130) = 8;
        auto request = f.request();
        request->finish(&f.load);
        auto copy = request->take();
        CHECK(!*reinterpret_cast<std::uint8_t**>(copy[0].bytes.data() + 120));
        CHECK(!*reinterpret_cast<std::uint16_t*>(copy[0].bytes.data() + 130));
    }
    {
        Fixture f;
        *reinterpret_cast<std::uint8_t**>(f.entry.data()) = f.contents.data();
        auto request = f.request();
        request->finish(&f.load);
        CHECK(rejects([&] { request->take(); }));
        CHECK(!f.creates && !f.sets && !f.refs && f.releases == 1 && f.force);
        CHECK(*reinterpret_cast<std::uint8_t**>(f.entry.data()) == f.contents.data());
    }
    {
        Fixture f;
        auto request = f.request();
        sandloader::active_type_capture.store(request);
        CHECK(sandloader::release_type_capture(request) && !sandloader::active_type_capture.load());
        CHECK(sandloader::finish_type_hook(f.module.data(), 7, &f.load) == 1234 && !request->finished());
        auto newer = f.request();
        sandloader::active_type_capture.store(newer);
        CHECK(!sandloader::release_type_capture(request) && sandloader::active_type_capture.load() == newer);
        CHECK(sandloader::release_type_capture(newer));
    }
}
}  // namespace
int main() {
    try {
        run();
        requests();
        std::cout << "Native YTYP request/cancel, capture, owned aligned definitions, cleanup, errors and unrelated "
                     "loads passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
