#include "game/native_clouds.cpp"
#include <iostream>
#include <thread>
#include <vector>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace {
template <class F>
bool rejects(F f) {
    try {
        f();
        return false;
    } catch (const std::exception&) { return true; }
}
void viewport_test() {
    using namespace sandloader::native_clouds;
    alignas(16) std::array<std::uint8_t, 0xae0> viewport_manager{};
    alignas(16) std::array<std::uint8_t, 0x120> main_camera{}, existing_camera{};
    auto& depth = *reinterpret_cast<int*>(viewport_manager.data() + 0xabc);
    auto stack = reinterpret_cast<void**>(viewport_manager.data() + 0xac0);
    *reinterpret_cast<void**>(viewport_manager.data() + 0xaa0) = main_camera.data();
    *reinterpret_cast<unsigned*>(viewport_manager.data() + 0xab8) =
        1;  // Empty-stack lookup in the dump reads this as a pointer.
    int manager = 0;
    auto push = [](void* object, void* camera) {
        auto bytes = static_cast<std::uint8_t*>(object);
        auto& count = *reinterpret_cast<int*>(bytes + 0xabc);
        *reinterpret_cast<void**>(bytes + 0xac0 + 8 * count++) = camera;
    };
    auto pop = [](void* object) {
        auto bytes = static_cast<std::uint8_t*>(object);
        auto& count = *reinterpret_cast<int*>(bytes + 0xabc);
        *reinterpret_cast<void**>(bytes + 0xac0 + 8 * --count) = nullptr;
    };
    void* expected_camera = main_camera.data();
    auto check_camera = [&] {
        CHECK(depth > 0);
        CHECK(stack[depth - 1] == expected_camera);
    };
    CloudCommands gate(&manager, [&](void*, const Command&) { check_camera(); });
    gate.pause();
    CHECK(!gate.enter(&manager, {Kind::weather, 1}));
    resume_in_viewport(gate, viewport_manager.data(), push, pop, check_camera);
    CHECK(depth == 0 && stack[0] == nullptr && !gate.ready());
    for (int current_depth : {1, 3}) {
        depth = current_depth;
        stack[depth - 1] = existing_camera.data();
        expected_camera = existing_camera.data();
        auto before = viewport_manager;
        gate.pause();
        CHECK(!gate.enter(&manager, {Kind::script, 2}));
        resume_in_viewport(gate, viewport_manager.data(), push, pop, check_camera);
        CHECK(viewport_manager == before && !gate.ready());
        stack[depth - 1] = nullptr;
        depth = 0;
    }
    expected_camera = main_camera.data();
    gate.pause();
    CHECK(!gate.enter(&manager, {Kind::weather, 1}));
    CHECK(rejects([&] {
        resume_in_viewport(gate, viewport_manager.data(), push, pop, [&] {
            check_camera();
            throw std::runtime_error("restore failure");
        });
    }));
    CHECK(depth == 0 && stack[0] == nullptr && gate.ready());
    for (int invalid_depth : {-1, 4}) {
        depth = invalid_depth;
        CHECK(rejects([&] { resume_in_viewport(gate, viewport_manager.data(), push, pop, check_camera); }));
        CHECK(depth == invalid_depth && gate.ready());
    }
    depth = 0;
    for (void* invalid : {static_cast<void*>(nullptr), reinterpret_cast<void*>(1)}) {
        *reinterpret_cast<void**>(viewport_manager.data() + 0xaa0) = invalid;
        CHECK(rejects([&] { resume_in_viewport(gate, viewport_manager.data(), push, pop, check_camera); }));
        CHECK(depth == 0 && stack[0] == nullptr && gate.ready());
    }
    *reinterpret_cast<void**>(viewport_manager.data() + 0xaa0) = main_camera.data();
    resume_in_viewport(gate, viewport_manager.data(), push, pop, check_camera);
    CHECK(depth == 0 && stack[0] == nullptr && !gate.ready());

    bool fail_replay = true;
    CloudCommands replay(&manager, [&](void*, const Command&) {
        check_camera();
        if (std::exchange(fail_replay, false)) throw std::runtime_error("replay failure");
    });
    replay.pause();
    CHECK(!replay.enter(&manager, {Kind::script, 3}));
    CHECK(rejects([&] { resume_in_viewport(replay, viewport_manager.data(), push, pop, check_camera); }));
    CHECK(depth == 0 && stack[0] == nullptr && replay.ready());
    resume_in_viewport(replay, viewport_manager.data(), push, pop, check_camera);
    CHECK(depth == 0 && stack[0] == nullptr && !replay.ready());
}
void layers_test() {
    using namespace sandloader;
    using namespace sandloader::native_clouds;
    std::array<std::uint8_t, 2112> manager{};
    std::array<CloudHatBytes, 2> hats{};
    std::array<CloudLayerBytes, 4> layers{};
    std::vector<std::uint8_t> drawlist(85000);
    std::array<RetirementReference, 4> queued{};
    std::uint8_t module = 0;
    cloud_hat_array(manager.data()) = {hats.data(), 2, 2};
    for (unsigned i = 0; i < 2; ++i) {
        std::strcpy(reinterpret_cast<char*>(hats[i].data() + 64), i ? "Stormy" : "Clear");
        cloud_layer_array(hats[i]) = {layers.data() + 2 * i, 2, 2};
    }
    for (unsigned i = 0; i < 4; ++i) {
        *reinterpret_cast<unsigned*>(layers[i].data() + 8) = i + 10;
        *reinterpret_cast<int*>(layers[i].data() + 60) = i;
    }
    *reinterpret_cast<int*>(manager.data() + 1856) = 0;
    *reinterpret_cast<int*>(manager.data() + 1860) = -1;
    hats[0][153] = hats[0][154] = hats[0][155] = 1;
    layers[0][56] = layers[0][58] = layers[0][120] = layers[0][121] = 1;
    layers[1][56] = 1;  // Requested, not resident yet.
    layers[2][57] = 1;  // Preloaded only.
    layers[3][57] = 1;
    *reinterpret_cast<int*>(layers[3].data() + 60) = -1;  // UnloadAll lost the slot, but kept the preload.
    auto& queue = *reinterpret_cast<NativeArray<RetirementReference>*>(drawlist.data() + 1488);
    queue = {queued.data(), 1, 1};
    queued[0] = {&module, 42};
    std::vector<unsigned> cleared;
    std::vector<std::string> restored;
    int lock_depth = 0;
    LayerCallbacks callbacks;
    callbacks.lookup = [](unsigned name) { return static_cast<int>(name - 10); };
    callbacks.inspect = [](unsigned index) {
        return StreamingState{0, index == 100 ? 1u : 2u, index == 100 ? 1 : 0, index == 100};
    };
    callbacks.clear = [&](unsigned index) {
        CHECK(cloud_hats_idle(manager.data()));
        CHECK(!lock_depth);
        cleared.push_back(index);
    };
    callbacks.lock = [&](void* pointer) {
        CHECK(pointer == drawlist.data() + 84656);
        CHECK(lock_depth++ == 0);
    };
    callbacks.unlock = [&](void*) { CHECK(--lock_depth == 0); };
    callbacks.preload = [&](void* pointer) {
        restored.emplace_back("preload:" + std::string(reinterpret_cast<char*>(pointer) + 64));
    };
    callbacks.start = [&](void* pointer, float duration, float elapsed, bool assumed) {
        CHECK(duration == 0 && elapsed == 0 && !assumed);
        restored.emplace_back("start:" + std::string(reinterpret_cast<char*>(pointer) + 64));
    };
    CloudLayers state(manager.data(), drawlist.data(), &module, 100, callbacks);
    auto before = layers;
    CHECK(!state.release() && layers == before && queue.count == 1 && cleared.empty() && !lock_depth);
    queue.capacity = 4;
    CHECK(state.release() && cloud_hats_idle(manager.data()) && !lock_depth);
    CHECK(queue.count == 2 && queued[0].index == 42 && queued[1].module == &module && queued[1].index == 0);
    CHECK((cleared == std::vector<unsigned>{100, 101, 102, 103}));
    CHECK(state.release() && queue.count == 2 && cleared.size() == 4);
    // Staging replaces the array and can change layers; restoration uses the new objects.
    auto replacement = hats;
    cloud_layer_array(replacement[1]) = {nullptr, 0, 0};
    cloud_hat_array(manager.data()) = {replacement.data(), 2, 2};
    replacement[1][64] = 'X';
    CHECK(rejects([&] { state.restore(); }) && restored.empty());
    replacement[1][64] = 'S';
    state.restore();
    CHECK((restored == std::vector<std::string>{"preload:Stormy", "start:Clear"}));
    state.restore();
    CHECK(restored.size() == 2);
    CHECK(rejects([&] { state.release(); }));
    cloud_hat_array(manager.data()) = {hats.data(), 2, 2};

    // Retained request indices alone must not resurrect an explicitly unloaded hat.
    restored.clear();
    cleared.clear();
    queue.count = 0;
    CloudLayers unloaded(manager.data(), drawlist.data(), &module, 100, callbacks);
    CHECK(unloaded.release());
    unloaded.restore();
    CHECK(restored.empty() && cleared.empty() && !queue.count);

    // Validation failures leave the native queue and all layer state unchanged.
    cloud_layer_array(hats[1]) = {layers.data() + 2, 2, 2};
    layers[0][56] = layers[0][58] = 1;
    *reinterpret_cast<int*>(layers[0].data() + 60) = 0;
    auto fails_before_change = [&](auto corrupt) {
        auto saved_layers = layers;
        auto saved_hats = hats;
        CloudLayers candidate(manager.data(), drawlist.data(), &module, 100, callbacks);
        corrupt();
        auto expected = layers;
        CHECK(rejects([&] { candidate.release(); }));
        CHECK(layers == expected && !queue.count && cleared.empty() && !lock_depth);
        layers = saved_layers;
        hats = saved_hats;
    };
    fails_before_change([&] { layers[0][58] = 0; });
    fails_before_change([&] { *reinterpret_cast<unsigned*>(drawlist.data() + 172) = 4; });
    *reinterpret_cast<unsigned*>(drawlist.data() + 172) = 0;
    fails_before_change([&] { queue.data = nullptr; });
    queue.data = queued.data();
    auto old_inspect = callbacks.inspect;
    callbacks.inspect = [](unsigned) { return StreamingState{}; };
    fails_before_change([] {});
    callbacks.inspect = old_inspect;
    layers[0][56] = 0;
    CHECK(rejects([&] { CloudLayers invalid(manager.data(), drawlist.data(), &module, 100, callbacks); }));
    layers[0][56] = 1;
    *reinterpret_cast<int*>(layers[0].data() + 60) = 3;
    CHECK(rejects([&] { CloudLayers stale(manager.data(), drawlist.data(), &module, 100, callbacks); }));
    *reinterpret_cast<int*>(layers[0].data() + 60) = 0;
    layers[1][56] = layers[1][58] = 1;
    *reinterpret_cast<int*>(layers[1].data() + 60) = 0;
    *reinterpret_cast<unsigned*>(layers[1].data() + 8) = 10;
    fails_before_change([] {});  // Two layer references cannot be released from a single native ref.
    callbacks.inspect = [](unsigned) { return StreamingState{0, 1, 2, true}; };
    CloudLayers shared(manager.data(), drawlist.data(), &module, 100, callbacks);
    CHECK(shared.release() && queue.count == 2 && queued[0].index == 0 && queued[1].index == 0);
    CHECK((cleared == std::vector<unsigned>{100}));

    queue.count = 0;
    cleared.clear();
    layers = before;
    bool fail_clear = true;
    callbacks.clear = [&](unsigned index) {
        CHECK(cloud_hats_idle(manager.data()));
        if (index == 101 && std::exchange(fail_clear, false))
            throw std::runtime_error("validation failed before native clear");
        cleared.push_back(index);
    };
    CloudLayers retry(manager.data(), drawlist.data(), &module, 100, callbacks);
    CHECK(rejects([&] { retry.release(); }) && queue.count == 1 && cloud_hats_idle(manager.data()));
    CHECK(retry.release() && queue.count == 1);
    CHECK((cleared == std::vector<unsigned>{100, 100, 101, 102, 103}));
}
void run() {
    using namespace sandloader::native_clouds;
    std::uint8_t manager = 0, other = 0;
    std::vector<Command> calls;
    CloudCommands gate(&manager, [&](void* self, const Command& command) {
        CHECK(self == &manager);
        calls.push_back(command);
    });
    {
        auto call = gate.enter(&manager, {Kind::script, 2, 3.5f});
        CHECK(call);
        gate.pause();
        CHECK(!gate.ready());
        // Descendants of an admitted call must finish before suspension is ready.
        CHECK(gate.enter(&manager, {Kind::weather, 1, 0}));
        bool deferred = false, suppressed = false;
        std::thread producer([&] {
            deferred = !gate.enter(&manager, {Kind::weather, 4, 1.25f, true});
            suppressed = !gate.enter(&manager, {Kind::update});
        });
        producer.join();
        CHECK(deferred && suppressed);
        CHECK(gate.enter(&other, {Kind::unload_all}));
        CHECK(rejects([&] { gate.resume([] {}); }));
    }
    CHECK(gate.ready());
    CHECK(!gate.enter(&manager, {Kind::preload}, "Stormy01"));
    CHECK(!gate.enter(&manager, {Kind::unload_all}));
    CHECK(!gate.enter(&manager, {Kind::load_name, 0, 2.75f}, "Snowy01"));
    CHECK(!gate.enter(&manager, {Kind::unload_name, 0, 1.5f}, "Snowy01"));
    CHECK(!gate.enter(&manager, {Kind::flush, 0, 0, true}));
    CHECK(!gate.enter(&manager, {Kind::flush, 0, 0, false}));
    CHECK(rejects([&] { gate.resume([] { throw std::runtime_error("restore failed"); }); }));
    CHECK(gate.ready() && calls.empty());
    bool restored = false;
    gate.resume([&] {
        restored = true;
        CHECK(!gate.ready());
        CHECK(gate.enter(&manager, {Kind::weather, 1, 0}));  // Native restore may call hooked methods recursively.
    });
    CHECK(restored && !gate.ready() && calls.size() == 7);
    CHECK(calls[0].kind == Kind::weather && calls[0].index == 4 && calls[0].seconds == 1.25f && calls[0].flag);
    CHECK(calls[1].kind == Kind::preload && std::string(calls[1].name.data()) == "Stormy01");
    CHECK(calls[2].kind == Kind::unload_all && calls[3].kind == Kind::load_name && calls[4].kind == Kind::unload_name);
    CHECK(calls[3].seconds == 2.75f && calls[4].seconds == 1.5f);
    CHECK(calls[5].flag && !calls[6].flag);
    CHECK(gate.enter(&manager, {Kind::script}));
    CHECK(rejects([&] { gate.resume([] {}); }));

    calls.clear();
    gate.pause();
    char name[] = "Nimbus";
    CHECK(!gate.enter(&manager, {Kind::preload}, name));
    name[0] = 'x';
    std::string too_long(80, 'a');
    CHECK(!gate.enter(&manager, {Kind::preload}, too_long.c_str()));
    gate.resume([] {});
    CHECK(calls.size() == 1 && std::string(calls[0].name.data()) == "Nimbus");

    calls.clear();
    gate.pause();
    gate.resume([&] {
        bool queued = false;
        std::thread producer([&] { queued = !gate.enter(&manager, {Kind::script, 9, 4.f}); });
        producer.join();
        CHECK(queued);
        CHECK(rejects([&] { gate.pause(); }));
    });
    CHECK(calls.size() == 1 && calls[0].index == 9);

    bool recursive = false;
    CloudCommands replay(&manager, [&](void* self, const Command& command) {
        CHECK(command.kind == Kind::load_name);
        CHECK(replay.enter(self, {Kind::script, 5, 2.f}));
        recursive = true;
    });
    replay.pause();
    CHECK(!replay.enter(&manager, {Kind::load_name}, "Stormy01"));
    replay.resume([] {});
    CHECK(recursive);
    for (int i = 0; i < 3; ++i) {
        replay.pause();
        CHECK(replay.ready());
        replay.resume([] {});
    }

    calls.clear();
    CloudCommands during_replay(&manager, [&](void*, const Command& command) {
        calls.push_back(command);
        if (command.index == 1) {
            bool queued = false;
            std::thread producer([&] { queued = !during_replay.enter(&manager, {Kind::script, 2}); });
            producer.join();
            CHECK(queued);
        }
    });
    during_replay.pause();
    CHECK(!during_replay.enter(&manager, {Kind::script, 1}));
    during_replay.resume([] {});
    CHECK(calls.size() == 2 && calls[0].index == 1 && calls[1].index == 2);
    CHECK(during_replay.enter(&manager, {Kind::update}));
}
}  // namespace
int main() {
    try {
        run();
        layers_test();
        viewport_test();
        std::cout << "Cloud command gate, layer ownership, deferred release, preload restoration and rollback checks "
                     "passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
