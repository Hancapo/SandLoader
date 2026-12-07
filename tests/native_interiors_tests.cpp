// Live interior game side without the game: proxy pool decoding, the streaming override map, the "nobody uses
// the interior" rule, the on/off switch (pending, timeout, ordering, rollback) with fake natives, the level-init
// activation order and the guard fallback (restart-only).
#include "game/native_interiors.cpp"
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
using namespace sandloader;
using namespace sandloader::native_interiors;
namespace {
template <class F>
bool throws(F f) {
    try {
        f();
    } catch (const std::exception&) { return true; }
    return false;
}
template <class F>
std::string error_of(F f) {
    try {
        f();
    } catch (const std::exception& e) { return e.what(); }
    return {};
}
template <class T>
void put(std::uint8_t* at, T value) {
    std::memcpy(at, &value, sizeof(T));
}
void pool_layout() {
    // InteriorProxyPool_Create 0xC4D0A0: EncA = ROL8(EncB,28) ^ ROR8(ROL8(~pool,32),(ROL8(EncB,28)&0x1f)+3).
    alignas(16) std::uint8_t pool[32]{};
    auto p = reinterpret_cast<std::uint64_t>(pool);
    for (std::uint64_t b : {0x0123456789abcdefull, 0xfedcba9876543210ull, 0x1ull}) {
        auto v = std::rotl(b, 28);
        auto a = v ^ std::rotr(std::rotl(~p, 32), static_cast<int>((v & 0x1f) + 3));
        CHECK(decode_pool(1, a, b) == pool && !decode_pool(0, a, b));
    }
    // Pool: +8 data, +16 flags (bit 7 free), +24 count, +28 stride 224; proxy fields as InitFromInstanceDef writes them.
    std::vector<std::uint8_t> data(224 * 3), flags{0x00, 0x80, 0x01};
    std::uint8_t header[32]{};
    put(header + 8, data.data());
    put(header + 16, flags.data());
    put<std::int32_t>(header + 24, 3);
    put<std::int32_t>(header + 28, 224);
    auto use = pool_use(header);
    CHECK(use.capacity == 3 && use.used == 2);
    auto proxy = data.data() + 224 * 2;
    put<std::int32_t>(proxy + 16, 77);
    put<std::uint16_t>(proxy + 28, 0x403);
    proxy[40] = 2;
    proxy[43] = 5;
    for (int i = 30; i < 38; ++i) proxy[i] = 1;
    put<std::uint32_t>(proxy + 212, 0xabcdef01);
    put(proxy + 96, std::array<float, 3>{1, 2, 3});
    put(proxy + 112, std::array<float, 3>{-1, -1, -1});
    put(proxy + 128, std::array<float, 3>{4, 4, 4});
    std::uint8_t sets[24]{};
    put<std::uint32_t>(sets, 0x11);
    put<std::uint32_t>(sets + 8, 7);
    put<std::uint32_t>(sets + 12, 0x22);
    put(proxy + 192, static_cast<std::uint8_t*>(sets));
    put<std::uint16_t>(proxy + 200, 2);
    auto read = read_proxy(header, proxy);
    CHECK(read.index == 2 && read.slot == 77 && read.archetype == 0xabcdef01 && read.state == 2 && read.group == 5);
    CHECK(read.pinned && read.exit_portals == 3 && !read.requested && read.position[2] == 3 &&
          read.entities.max[0] == 4);
    CHECK(read.sets.size() == 2 && read.sets[0].first == 0x11 && read.sets[0].second == 7 &&
          read.sets[1].first == 0x22);
    proxy[33] = 4;
    CHECK(read_proxy(header, proxy).requested);
    put<std::int32_t>(header + 28, 200);
    CHECK(throws([&] { read_proxy(header, proxy); }));
    CHECK(throws([] { pool_use(nullptr); }));
}
void override_map() {
    // strStreamingInfoManager +344 buckets, +352 bucket count; nodes {u32 index, u32 previous handle, next}.
    struct Node {
        std::uint32_t key, value;
        Node* next;
    };
    Node third{21, 0x10002, nullptr}, first{5, 0x20003, &third}, second{10, 1, nullptr};
    Node* buckets[4]{nullptr, &first, &second, nullptr};
    std::uint8_t manager[400]{};
    put(manager + 344, static_cast<Node**>(buckets));
    put<std::uint16_t>(manager + 352, 4);
    CHECK(overridden(manager, 5) && overridden(manager, 21) && overridden(manager, 10));
    CHECK(!overridden(manager, 13) && !overridden(manager, 6));
    put<std::uint16_t>(manager + 352, 0);
    CHECK(!overridden(manager, 5));
}
map_data::Box box(float lo, float hi) { return {{lo, lo, lo}, {hi, hi, hi}}; }
void blockers() {
    Proxy idle;
    idle.index = 7;
    Player away;
    away.position = {500, 500, 0};
    away.location = 0xfffcffff;
    CHECK(interior_blocker(idle, away, false, box(0, 10), true).empty());
    // No player-position rule: standing next to or inside the interior does not block a switch.
    auto close = away;
    close.position = {5, 5, 5};
    CHECK(interior_blocker(idle, close, false, box(0, 10), false).empty() &&
          interior_blocker(idle, close, false, box(0, 10), true).empty());
    auto inside = away;
    inside.location = 0x00030007;
    CHECK(interior_blocker(idle, inside, false, box(0, 10), false).empty());
    auto loaded = idle;
    loaded.state = 1;
    CHECK(interior_blocker(loaded, away, false, box(0, 10), true).find("loaded") != std::string::npos);
    CHECK(interior_blocker(loaded, away, false, box(0, 10), false).empty());  // showing does not need it unloaded
    auto requested = idle;
    requested.requested = true;
    CHECK(interior_blocker(requested, away, false, box(0, 10), true).find("uses") != std::string::npos);
    auto pinned = idle;
    pinned.pinned = true;
    CHECK(interior_blocker(pinned, away, false, box(0, 10), true).find("script") != std::string::npos);
    CHECK(interior_blocker(idle, away, true, box(0, 10), true).find("script") != std::string::npos);
    CHECK(interior_blocker(std::nullopt, std::nullopt, false, box(0, 10), true).empty());
}
// A tiny world: map slots with streaming status, ignore bits and proxies; REQUEST/REMOVE_IPL like the game's core
// (RemoveGroup removes a loaded map at once and hides its parent; a load may still complete afterwards).
struct World {
    struct Slot {
        bool ignored = true;
        std::uint32_t status = 0;
        int parent = -1;
    };
    std::vector<Slot> slots;
    std::map<unsigned, Proxy> proxies;
    std::optional<Player> me = Player{{1000, 1000, 0}, 0xfffcffff};
    std::string busy;
    std::uint64_t clock = 1000;
    std::vector<std::string> events;
    std::optional<bool> published;
    bool pinned = false;
    InteriorSwitch make(bool on) {
        InteriorSwitch change;
        change.on = on;
        for (unsigned i = 0; i < slots.size(); ++i)
            change.maps.push_back({i, 0x100 + i, proxies.contains(i), box(0, 10)});
        change.busy = [this] { return busy; };
        change.state = [this](unsigned i) {
            StreamingState s;
            s.flags = slots.at(i).status;
            return s;
        };
        change.ignored = [this](unsigned i) { return slots.at(i).ignored; };
        change.pinned = [this](unsigned) { return pinned; };
        change.proxy = [this](unsigned i) {
            auto found = proxies.find(i);
            return found == proxies.end() ? std::optional<Proxy>{} : std::optional<Proxy>(found->second);
        };
        change.player = [this] { return me; };
        change.request = [this](unsigned i) {
            events.push_back(std::format("request {}", i));
            for (int s = static_cast<int>(i); s >= 0; s = slots[s].parent) slots[s].ignored = false;
        };
        change.remove = [this](unsigned i) {
            events.push_back(std::format("remove {}", i));
            for (int s = static_cast<int>(i); s >= 0; s = slots[s].parent) {
                slots[s].ignored = true;
                if (slots[s].status == 1) slots[s].status = 0;
            }
        };
        change.publish = [this](bool value) { published = value; };
        change.now = [this] { return clock; };
        change.log = [this](const std::string& line) { events.push_back("log " + line); };
        return change;
    }
    std::size_t count(std::string_view prefix) const {
        return static_cast<std::size_t>(
            std::count_if(events.begin(), events.end(), [&](const std::string& e) { return e.starts_with(prefix); }));
    }
};
std::size_t position(const std::vector<std::string>& events, std::string_view event) {
    auto found = std::find(events.begin(), events.end(), event);
    if (found == events.end()) throw std::runtime_error("missing event " + std::string(event));
    return static_cast<std::size_t>(found - events.begin());
}
World interior_world() {
    World world;
    world.slots.resize(2);
    world.slots[1].parent = 0;
    Proxy proxy;
    proxy.index = 4;
    world.proxies[0] = proxy;
    return world;
}
void switch_on() {
    auto world = interior_world();
    auto change = world.make(true);
    CHECK(change.apply() && change.applied);
    CHECK(position(world.events, "request 0") < position(world.events, "request 1") && world.published == true);
    CHECK(!world.slots[0].ignored && !world.slots[1].ignored && world.count("log SL413") == 1 &&
          world.count("log SL414") == 1);
    // Rollback (Enabled could not be saved): hidden again children first, and only once nothing is loading.
    world.slots[0].status = 2;
    CHECK(!change.rollback());
    CHECK(position(world.events, "remove 1") < world.events.size() && world.slots[0].ignored && world.slots[1].ignored);
    world.slots[0].status = 1;  // the load completed after RemoveGroup: removed again
    CHECK(change.rollback() && world.slots[0].status == 0 && world.published == false);
    CHECK(position(world.events, "remove 1") < position(world.events, "remove 0"));
    CHECK(world.count("log SL415") == 1 && change.rollback());
}
void switch_on_pending() {
    auto world = interior_world();
    world.me = Player{{5, 5, 12}, 0x00010004};  // standing inside where the interior appears: does not block
    world.slots[0].status = 2;                  // but a map still streaming does
    auto change = world.make(true);
    CHECK(!change.apply() && change.waiting.find("streaming") != std::string::npos && !change.touched);
    world.clock += InteriorSwitch::pending_timeout / 2;
    CHECK(!change.apply() && change.waiting.find("streaming") != std::string::npos);
    world.clock += InteriorSwitch::pending_timeout;
    auto error = error_of([&] { change.apply(); });
    CHECK(error.find("timed out") != std::string::npos && error.find("nothing was changed") != std::string::npos);
    // Nothing was touched: no request, no removal, no published state.
    CHECK(!world.count("request") && !world.count("remove") && !world.published && change.rollback() &&
          !world.count("remove"));
    CHECK(throws([&] { change.apply(); }));
    // The game itself busy (change set, island switch): pending as well.
    auto busy = interior_world();
    busy.busy = "an island switch is pending";
    auto waiting = busy.make(true);
    CHECK(!waiting.apply() && waiting.waiting.find("busy") != std::string::npos);
    busy.busy.clear();
    CHECK(waiting.apply());
    // A map still streaming in or out blocks too.
    auto streaming = interior_world();
    streaming.slots[1].status = 3;
    auto loading = streaming.make(true);
    CHECK(!loading.apply() && loading.waiting.find("streaming") != std::string::npos);
}
void switch_off() {
    auto world = interior_world();
    for (auto& slot : world.slots) {
        slot.ignored = false;
        slot.status = 1;
    }
    world.proxies[0].state = 2;  // populated: the player or camera is close
    auto change = world.make(false);
    CHECK(!change.apply() && change.waiting.find("loaded") != std::string::npos);
    world.proxies[0].state = 0;
    world.proxies[0].requested = true;
    CHECK(!change.apply() && change.waiting.find("uses") != std::string::npos);
    world.proxies[0].requested = false;
    world.pinned = true;
    CHECK(!change.apply() && change.waiting.find("script") != std::string::npos);
    world.pinned = false;
    CHECK(!world.count("remove"));
    world.slots[1].status = 2;  // still loading: waits, then the load completes
    CHECK(!change.apply());
    world.slots[1].status = 1;
    // Idle: REMOVE_IPL children first (RemoveGroup hides parents too); then waits until every map is unloaded.
    world.slots[0].status = 1;
    auto keep = world.make(false);
    keep.remove = [&](unsigned i) {
        world.events.push_back(std::format("remove {}", i));
        world.slots[i].ignored = true;
        if (i == 1) world.slots[i].status = 0;
    };
    CHECK(!keep.apply());
    CHECK(position(world.events, "remove 1") < position(world.events, "remove 0") && world.published == false);
    world.slots[0].status = 0;
    CHECK(keep.apply() && keep.applied && world.count("log SL414") == 1);
    // Rollback after a hide shows the interior again (always safe).
    CHECK(keep.rollback() && world.published == true && !world.slots[0].ignored && !world.slots[1].ignored);
}
void switch_off_timeout() {
    auto world = interior_world();
    for (auto& slot : world.slots) {
        slot.ignored = false;
        slot.status = 1;
    }
    auto change = world.make(false);
    change.remove = [&](unsigned i) {
        world.events.push_back(std::format("remove {}", i));
        world.slots[i].ignored = true;
    };  // refs keep it loaded
    CHECK(!change.apply());
    world.clock += InteriorSwitch::unload_timeout + 1;
    CHECK(error_of([&] { change.apply(); }).find("did not unload") != std::string::npos);
    CHECK(change.rollback() && !world.slots[0].ignored && world.published == true);
    // A script requesting the map again while it is hidden fails the switch; the rollback shows it again.
    auto again = interior_world();
    for (auto& slot : again.slots) {
        slot.ignored = false;
        slot.status = 1;
    }
    auto other = again.make(false);
    other.remove = [&](unsigned i) { again.slots[i].ignored = true; };
    CHECK(!other.apply());
    again.slots[0].ignored = false;
    CHECK(error_of([&] { other.apply(); }).find("requested again") != std::string::npos);
    CHECK(other.rollback() && again.published == true);
}
void activation() {
    LiveInteriorPackage on;
    on.mod_id = "On";
    on.maps = {{"on_int", 0x10, 0, {}, true, 0xa1, 0}, {"on_props", 0x11, 0x10, {}, false, 0, 1}};
    LiveInteriorPackage off;
    off.mod_id = "Off";
    off.maps = {{"off_int", 0x20, 0, {}, true, 0xa2, 0}};
    LiveInteriorPackage broken;
    broken.mod_id = "Broken";
    broken.maps = {{"broken_int", 0x30, 0, {}, true, 0xa3, 0}, {"broken_props", 0x31, 0x30, {}, false, 0, 1}};
    LiveInteriorPackage plain;
    plain.mod_id = "Plain";
    plain.maps = {{"plain_props", 0x40, 0, {}, false, 0, 0}};
    std::map<std::string, unsigned> slots{{"on_int", 1},     {"on_props", 2},     {"off_int", 3},
                                          {"broken_int", 4}, {"broken_props", 5}, {"plain_props", 6}};
    std::map<unsigned, bool> ignored{{1, true}, {2, true}, {3, true}, {4, true}, {5, true}, {6, false}};
    std::vector<std::string> events;
    Activation game{[&](std::string_view name) -> std::optional<unsigned> {
                        auto f = slots.find(std::string(name));
                        return f == slots.end() ? std::nullopt : std::optional<unsigned>(f->second);
                    },
                    [&](unsigned) -> std::uint32_t { return 0x2900; },
                    [&](unsigned slot) -> std::optional<Proxy> {
                        if (slot == 4) return std::nullopt;  // def initialised without a proxy: must never be shown
                        Proxy p;
                        p.archetype = slot == 1 ? 0xa1 : 0xa2;
                        return p;
                    },
                    [&](unsigned slot) { return ignored[slot]; },
                    [&](unsigned slot) {
                        events.push_back(std::format("request {}", slot));
                        ignored[slot] = false;
                    },
                    [&](const std::string& line) { events.push_back(line); }};
    std::set<std::string> enabled{"On", "Broken", "Plain"};
    activate_packages(
        {on, off, broken, plain}, [&](const std::string& id) { return enabled.contains(id); }, game, "level init");
    CHECK(position(events, "request 1") < position(events, "request 2"));
    CHECK(std::find(events.begin(), events.end(), "request 3") == events.end());  // disabled
    CHECK(std::find(events.begin(), events.end(), "request 4") == events.end() &&
          std::find(events.begin(), events.end(), "request 5") == events.end());
    CHECK(std::any_of(events.begin(), events.end(), [](const std::string& e) {
        return e.starts_with(
            "ERROR SL496 LIVE INTERIOR level init: mod=Broken stays hidden: broken_int has no interior proxy");
    }));
    CHECK(std::find(events.begin(), events.end(), "request 6") ==
          events.end());  // already visible: not requested again
    CHECK(std::count_if(events.begin(), events.end(), [](const std::string& e) { return e.starts_with("SL412"); }) ==
          3);
    // A map that is not script-managed (served without the flag) is never requested.
    events.clear();
    Activation flagless = game;
    flagless.flags = [](unsigned) -> std::uint32_t { return 0x2800; };
    ignored = {{1, true}, {2, true}};
    activate_packages({on}, [](const std::string&) { return true; }, flagless, "map change set");
    CHECK(events.size() == 1 && events[0].find("not an initialised script-managed map") != std::string::npos);
}
void guards_and_fallback() {
    CHECK(!unsupported(nullptr).empty());
    std::vector<std::uint8_t> not_the_game(4096);
    CHECK(unsupported(not_the_game.data()) == "function RVA 931640 differs");
    CHECK(!armed());
    std::vector<std::string> lines;
    Trace trace([&](std::string_view line) { lines.emplace_back(line); });
    Discovery none;
    CHECK(!arm(fs::path("C:/missing/GTA5_Enhanced.exe"), none, trace) && unavailable() == "no live interior packages" &&
          lines.empty());
    Discovery qualifying;
    LiveInteriorPackage package;
    package.mod_id = "Interior";
    package.archive = "update/x64/dlcpacks/myint/dlc.rpf";
    package.maps = {{"myint_int", 0x10, 0, {}, true, 0xa1, 0}};
    qualifying.live_interiors.push_back(package);
    // Not the supported executable (any guard mismatch behaves the same): WARN SL493, live interiors stay off.
    char self[MAX_PATH]{};
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    CHECK(!arm(fs::path(self), qualifying, trace) && !armed());
    CHECK(lines.size() == 1 && lines[0].starts_with("WARN SL493 LIVE INTERIOR switching disabled") &&
          !unavailable().empty());
    // The transaction refuses as restart-only before touching any game state.
    auto error = error_of([&] { NativeInteriorTransaction t(not_the_game.data(), package, true, trace); });
    CHECK(error.starts_with(
        "Restart required: update/x64/dlcpacks/myint/dlc.rpf: live interior switching is unavailable (SL493: "));
    CHECK(!enabled("Interior"));
}
}  // namespace
int main() {
    try {
        pool_layout();
        override_map();
        blockers();
        switch_on();
        switch_on_pending();
        switch_off();
        switch_off_timeout();
        activation();
        guards_and_fallback();
        std::cout
            << "native interior tests passed (pool, override map, blockers, switch, activation, SL493 fallback)\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << "\n";
        return 1;
    }
}
