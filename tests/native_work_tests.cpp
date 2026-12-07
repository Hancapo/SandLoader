#include "game/native_work.cpp"
#include <future>
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace {
__declspec(noinline) int target(int value) { return value * 3 + 7; }
int (*original)(int) = nullptr;
int replacement(int value) { return original(value) + 100; }
void run() {
    sandloader::native_work::WorkGate gate;
    {
        auto call = gate.enter();
        CHECK(!gate.try_hold());
        auto nested = gate.enter();
        CHECK(!gate.try_hold());
    }
    {
        auto epoch = gate.try_hold();
        CHECK(epoch);
        auto nested = gate.enter();  // The epoch owner can invoke its own native helpers.
        std::promise<void> started, entered;
        auto done = entered.get_future();
        auto thread = std::async(std::launch::async, [&] {
            started.set_value();
            auto call = gate.enter();
            entered.set_value();
        });
        started.get_future().wait();
        auto blocked = done.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout;
        epoch.reset();
        done.wait();
        thread.get();
        CHECK(blocked);
    }
    CHECK(gate.try_hold());
    auto address = reinterpret_cast<std::uint8_t*>(&target);
    sandloader::Bytes before(address, address + 16);
    auto digest = sandloader::native_ui::sha256(before);
    CHECK(MH_Initialize() == MH_OK);
    CHECK(MH_CreateHook(address, reinterpret_cast<void*>(&replacement), reinterpret_cast<void**>(&original)) == MH_OK);
    CHECK(MH_EnableHook(address) == MH_OK);
    CHECK(!sandloader::native_ui::function_matches(address, 0, 16, digest));
    sandloader::native_ui::remember_hook(address, before, digest, reinterpret_cast<void*>(&replacement));
    CHECK(sandloader::native_ui::function_matches(address, 0, 16, digest));
    CHECK(sandloader::native_ui::owned_hook_matches(address, reinterpret_cast<void*>(&replacement)));
    CHECK(!sandloader::native_ui::owned_hook_matches(address, reinterpret_cast<void*>(&target)));
    DWORD protection = 0, ignored = 0;
    CHECK(VirtualProtect(address, 16, PAGE_EXECUTE_READWRITE, &protection));
    auto saved = address[12];
    address[12] ^= 1;
    CHECK(!sandloader::native_ui::function_matches(address, 0, 16, digest));
    address[12] = saved;
    CHECK(VirtualProtect(address, 16, protection, &ignored));
    CHECK(MH_DisableHook(address) == MH_OK && MH_RemoveHook(address) == MH_OK);
    CHECK(!sandloader::native_ui::owned_hook_matches(address, reinterpret_cast<void*>(&replacement)));
    CHECK(sandloader::native_ui::function_matches(address, 0, 16, digest));
}
}  // namespace
int main() {
    try {
        run();
        std::cout << "Native work exclusion, nesting, thread blocking and owned-hook guards passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
