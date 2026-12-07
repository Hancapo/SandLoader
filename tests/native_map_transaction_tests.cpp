#include "game/native_map_data.cpp"
#include "game/native_map_capability.cpp"
#include "game/native_map_switch.cpp"
#include "game/native_map_transaction.cpp"
#include "ybn_fixtures.hpp"
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
using namespace sandloader;
namespace {
template <class F>
bool throws(F f) {
    try {
        f();
    } catch (const std::exception&) { return true; }
    return false;
}
void files_and_plans() {
    CHECK(live_map_file("x64i.rpf/levels/gta5/a.rpf/a_props.ymap") && live_map_file("a.rpf/b.YTD") &&
          live_map_file("a.rpf/c.ydr"));
    CHECK(live_map_file("a.rpf/d.ydd") && live_map_file("a.rpf/e.ybn") && live_map_file("a.rpf/hi@e.YBN") &&
          live_map_file("a.rpf/f.ytyp"));
    CHECK(member_kind("a.rpf/e.ybn") == MemberKind::bounds && member_kind("hi@e.ybn") == MemberKind::bounds &&
          stem_of("x.rpf/hi@e.ybn") == "hi@e");
    CHECK(!live_map_file("a.rpf/_manifest.ymf") && !live_map_file("a.rpf/g.yft") &&
          !live_map_file("common.rpf/data/timecycle.xml"));
    CHECK(same_archive("x64i.rpf/levels/gta5/area.rpf", "X64I.RPF\\levels\\gta5\\area.rpf") &&
          same_archive("area.rpf", "x64i.rpf/levels/gta5/area.rpf"));
    CHECK(!same_archive("other.rpf", "x64i.rpf/levels/gta5/area.rpf") &&
          !same_archive("rea.rpf", "x64i.rpf/levels/gta5/area.rpf"));
    CHECK(!same_archive("update/update.rpf/x64/levels/gta5/area.rpf", "x64i.rpf/levels/gta5/area.rpf"));
    std::vector<ArchiveMember> before{
        {"a.ymap", "1"}, {"b.ymap", "2"}, {"c.ydr", "3"}, {"d.ybn", "4"}, {"_manifest.ymf", "5"}};
    auto accept = [](const std::string&) { return std::string(); };
    auto same = plan_archive(before, before, accept);
    CHECK(same.refusal.empty() && !same.changed() && same.manifest);
    auto after = before;
    after[0].digest = "1b";
    after[2].digest = "3b";
    std::vector<std::string> checked;
    auto changed = plan_archive(before, after, [&](const std::string& name) {
        checked.push_back(name);
        return std::string();
    });
    CHECK(changed.refusal.empty() && changed.maps == std::vector<std::string>{"a.ymap"} &&
          changed.assets == std::vector<std::string>{"c.ydr"});
    CHECK(checked == std::vector<std::string>{"a.ymap"});
    auto refused = plan_archive(before, after, [](const std::string&) { return std::string("map parent changes"); });
    CHECK(refused.refusal == "a.ymap: map parent changes");
    auto collision = before;
    collision[3].digest = "4b";
    CHECK(plan_archive(before, collision, accept).refusal.starts_with("d.ybn: .ybn files switch only after a restart"));
    auto manifest = before;
    manifest[4].digest = "5b";
    CHECK(plan_archive(before, manifest, accept).refusal.find("_manifest.ymf changes") != std::string::npos);
    auto added = before;
    added.push_back({"new.ymap", "6"});
    CHECK(plan_archive(before, added, accept).refusal.starts_with("new.ymap: adds a file"));
    auto removed = before;
    removed.pop_back();
    removed.pop_back();
    CHECK(plan_archive(before, removed, accept).refusal.find("removes a file") != std::string::npos);
    auto nested = before;
    nested.push_back({"inner.rpf", "7"});
    CHECK(plan_archive(nested, nested, accept).refusal == "inner.rpf: archive contains nested archives");
    CHECK(
        !plan_archive(std::vector<ArchiveMember>{{"a.ymap", "1"}}, std::vector<ArchiveMember>{{"a.ymap", "1"}}, accept)
             .manifest);
    // Streamed YTYPs switch only with a type check (same archetypes, same interior exit portals).
    std::vector<ArchiveMember> typed{{"a.ymap", "1"}, {"t.ytyp", "2"}};
    auto retyped = typed;
    retyped[1].digest = "2b";
    CHECK(plan_archive(typed, retyped, accept).refusal == "t.ytyp: .ytyp files switch only after a restart");
    auto types = plan_archive(typed, retyped, accept, accept);
    CHECK(types.refusal.empty() && types.types == std::vector<std::string>{"t.ytyp"} && types.changed() &&
          types.maps.empty());
    CHECK(plan_archive(typed, retyped, accept, [](const std::string&) {
              return std::string("type file removes archetype 0x1");
          }).refusal == "t.ytyp: type file removes archetype 0x1");
    CHECK(!plan_archive(typed, typed, accept, accept).changed());
}
// Phase 7: collisions in plan_archive. Without the collision check (guards differ) a changed .ybn stays restart-only.
void collision_plans() {
    auto accept = [](const std::string&) { return std::string(); };
    std::vector<ArchiveMember> before{
        {"a.ymap", "1"}, {"d.ybn", "4"}, {"hi@d.ybn", "5"}, {"int_room.ybn", "6"}, {"_manifest.ymf", "7"}};
    // Unchanged collisions never make an archive "changed" (nothing is rebound for them alone).
    auto same = plan_archive(before, before, accept, accept, accept);
    CHECK(same.refusal.empty() && same.bounds.empty() && !same.changed());
    auto edited = before;
    edited[1].digest = "4b";
    CHECK(plan_archive(before, edited, accept, accept).refusal == "d.ybn: .ybn files switch only after a restart");
    std::vector<std::string> checked;
    auto changed = plan_archive(before, edited, accept, accept, [&](const std::string& name) {
        checked.push_back(name);
        return std::string();
    });
    CHECK(changed.refusal.empty() && changed.bounds == std::vector<std::string>{"d.ybn"} && changed.changed() &&
          changed.maps.empty());
    CHECK(checked == std::vector<std::string>{"d.ybn"} && changed.manifest);
    // hi@ variant alone, and with the base collision.
    auto detail = before;
    detail[2].digest = "5b";
    CHECK(plan_archive(before, detail, accept, accept, accept).bounds == std::vector<std::string>{"hi@d.ybn"});
    auto both = edited;
    both[2].digest = "5b";
    CHECK((plan_archive(before, both, accept, accept, accept).bounds == std::vector<std::string>{"d.ybn", "hi@d.ybn"}));
    // The collision check's reason becomes the restart reason.
    CHECK(plan_archive(before, edited, accept, accept, [](const std::string&) {
              return std::string("the collision root is bound type 3, not a composite");
          }).refusal == "d.ybn: the collision root is bound type 3, not a composite");
    // New, removed and renamed collisions stay restart-only even with the check.
    auto added = before;
    added.push_back({"new.ybn", "8"});
    CHECK(plan_archive(before, added, accept, accept, accept).refusal ==
          "new.ybn: adds a collision file to the archive; new collisions switch only after a restart");
    auto removed = before;
    removed.erase(removed.begin() + 1);
    CHECK(plan_archive(before, removed, accept, accept, accept).refusal ==
          "d.ybn: removes a collision file from the archive; removed collisions switch only after a restart");
    auto renamed = before;
    renamed[1].name = "e.ybn";
    CHECK(plan_archive(before, renamed, accept, accept, accept).refusal.starts_with("e.ybn: adds a collision file"));
    // A collision change next to a map change: both are planned (one archive rebind).
    auto mixed = edited;
    mixed[0].digest = "1b";
    auto plan = plan_archive(before, mixed, accept, accept, accept);
    CHECK(plan.maps == std::vector<std::string>{"a.ymap"} && plan.bounds == std::vector<std::string>{"d.ybn"});
}
// The per-file collision check (transaction: built members; capability: the mod file) and the interior rule.
void collision_checks(const fs::path& fixtures) {
    using ybn_fixtures::Child;
    using ybn_fixtures::Collision;
    Collision stock;
    stock.children = {Child{{-5, -5, 0, 5, 5, 3}}};
    auto current = ybn_fixtures::ybn(stock);
    BoundsSlot slot;
    slot.extents = map_data::Box{{-6, -6, -1}, {6, 6, 4}};
    Collision wall = stock;
    wall.children.push_back(Child{{1, 1, 0, 2, 2, 3}});  // a wall inside the footprint
    auto next = ybn_fixtures::ybn(wall);
    CHECK(collision_refusal("", slot, next, std::span<const std::uint8_t>(current)).empty());
    CHECK(collision_refusal("", slot, next, std::nullopt).empty());
    // Guard mismatch: restart-only with the SL438 reason (NativeBounds::unsupported).
    CHECK(collision_refusal("function RVA 93a810 differs", slot, next, std::span<const std::uint8_t>(current)) ==
          "live collision switching is unavailable (SL438: function RVA 93a810 differs)");
    CHECK(NativeBounds::unsupported(nullptr) == "no verified game image");
    CHECK(collision_refusal("", std::nullopt, next, std::nullopt) ==
          "the collision file is not registered in the static bounds store");
    auto copy = slot;
    copy.flags = bounds_copy;
    CHECK(collision_refusal("", copy, next, std::nullopt).find("interior collision copy") != std::string::npos);
    Collision box = stock;
    box.type = 3;
    CHECK(collision_refusal("", slot, ybn_fixtures::ybn(box), std::span<const std::uint8_t>(current))
              .find("not a composite") != std::string::npos);
    Collision old = wall;
    old.version = 42;
    CHECK(collision_refusal("", slot, ybn_fixtures::ybn(old), std::nullopt).find("version is 42") != std::string::npos);
    Collision ramp = stock;
    ramp.children.push_back(Child{{4, 4, 0, 9, 5, 3}});  // leaves the slot's stock box
    CHECK(collision_refusal("", slot, ybn_fixtures::ybn(ramp), std::nullopt).find("grows beyond its streaming box") !=
          std::string::npos);
    auto fresh = slot;
    fresh.extents.reset();  // never initialised: the load grows it
    CHECK(collision_refusal("", fresh, ybn_fixtures::ybn(ramp), std::nullopt).empty());
    Collision hd = wall;
    for (auto& child : hd.children) child.type_flags = 2;
    CHECK(collision_refusal("", slot, ybn_fixtures::ybn(hd), std::span<const std::uint8_t>(current))
              .find("detail class") != std::string::npos);
    CHECK(collision_refusal("", slot, Bytes(12), std::nullopt).starts_with("the collision file cannot be read: "));
    CHECK(collision_refusal("", slot, next, std::span<const std::uint8_t>(Bytes(12)))
              .starts_with("the collision file it replaces cannot be read: "));
    // Interior collisions: copies exist and the interior is known; none may need to be created.
    CHECK(interior_collision_refusal(bounds_source, 2, 1, "").empty());
    CHECK(interior_collision_refusal(bounds_source, 2, std::nullopt, "").empty());
    CHECK(interior_collision_refusal(bounds_source, 2, 1, "function RVA c39930 differs") ==
          "live interior switching is unavailable (SL493: function RVA c39930 differs)");
    CHECK(interior_collision_refusal(bounds_source, 0, 1, "").find("new interior copies need a restart") !=
          std::string::npos);
    CHECK(interior_collision_refusal(bounds_source, 2, 0, "").find("cannot be identified") != std::string::npos);
    CHECK(interior_collision_refusal(0, 0, 1, "").find("made no collision copies") != std::string::npos);
    CHECK(interior_collision_refusal(0, 0, 0, "").empty() &&
          interior_collision_refusal(0, 0, std::nullopt, "bad").empty());
    // A Legacy collision and its conversion classify the same (FiveFury-written, tests/convert-fixtures).
    if (fixtures.empty() || !fs::exists(fixtures / "legacy.ybn")) {
        std::cout << "FiveFury YBN fixtures not built; Legacy collision check skipped\n";
        return;
    }
    auto legacy = read_loose(fixtures / "legacy.ybn"), enhanced = read_loose(fixtures / "enhanced.ybn");
    BoundsSlot stock_box;
    stock_box.extents = map_data::Box{{-1, -1, 0}, {1, 1, 4}};
    CHECK(collision_refusal("", stock_box, legacy, std::span<const std::uint8_t>(enhanced)).empty());
    CHECK(collision_refusal("", stock_box, enhanced, std::span<const std::uint8_t>(legacy)).empty());
    BoundsSlot small;
    small.extents = map_data::Box{{-1, -1, 0}, {1, 1, 2}};
    CHECK(collision_refusal("", small, legacy, std::nullopt).find("grows beyond") != std::string::npos);
    if (fs::exists(fixtures / "legacy-box.ybn"))
        CHECK(collision_refusal("", stock_box, read_loose(fixtures / "legacy-box.ybn"), std::nullopt)
                  .find("not a composite") != std::string::npos);
    std::cout << "Legacy and Enhanced FiveFury collisions classified alike\n";
}
// Fake StaticBounds store with the native layout read by native_map_data.cpp (slots, extents, box flags, copy map).
struct FakeBounds {
    Bytes store = Bytes(1024);
    std::vector<std::uint8_t> slots = std::vector<std::uint8_t>(16 * 6), valid{0, 0, 0, 0, 0, 0x80};
    std::vector<float> extents = std::vector<float>(8 * 6);
    std::vector<std::uint16_t> box = std::vector<std::uint16_t>(6);
    struct Node {
        unsigned copy, source;
        Node* next;
    };
    std::vector<Node> nodes = std::vector<Node>(4);
    std::vector<Node*> buckets = std::vector<Node*>(3);
    void flags(unsigned i, std::uint16_t value) { std::memcpy(slots.data() + 16 * i + 14, &value, 2); }
    FakeBounds() {
        auto put = [&](std::size_t at, auto value) { std::memcpy(store.data() + at, &value, sizeof(value)); };
        put(8, 1000u);
        put(64, slots.data());
        put(72, valid.data());
        put(80, 6u);
        put(84, 16u);
        put(216, extents.data());
        put(232, box.data());
        put(512, buckets.data());
        put(520, std::uint16_t(3));
        for (unsigned i = 0; i < 6; ++i)
            for (int k = 0; k < 3; ++k) {
                extents[8 * i + k] = -1.f - i;
                extents[8 * i + 4 + k] = 1.f + i;
            }
        // Slot 2 never initialised (min > max on one axis).
        extents[8 * 2 + 1] = 5.f;
        // Source 1 (0x4000) with copies 3 and 4; slot 0 is a copy of another source (5 is free).
        flags(1, bounds_source);
        flags(3, bounds_copy);
        flags(4, bounds_copy);
        flags(0, bounds_copy);
        nodes[0] = {3, 1, nullptr};
        nodes[1] = {0, 9, nullptr};
        nodes[2] = {4, 1, nullptr};
        // Bucket = copy % 3: copies 0 and 3 share bucket 0 (chained), copy 4 is in bucket 1.
        nodes[1].next = &nodes[0];
        buckets[0] = &nodes[1];
        buckets[1] = &nodes[2];
        box[1] = (1u << 6) | 4u | 1u;
    }
};
void bounds_layout() {
    FakeBounds fake;
    auto store = fake.store.data();
    auto source = bounds_slot(store, 1);
    CHECK(source.flags == bounds_source && source.extents && source.extents->min[0] == -2.f &&
          source.extents->max[2] == 2.f && source.detail == 1);
    CHECK(!bounds_slot(store, 2).extents && bounds_slot(store, 0).extents);
    CHECK(!bounds_entry(store, 5) && !bounds_entry(store, 6) && throws([&] { bounds_slot(store, 5); }));
    CHECK(bounds_copies(store, 1) == std::vector<unsigned>({3, 4}) &&
          bounds_copies(store, 9) == std::vector<unsigned>{0} && bounds_copies(store, 2).empty());
    CHECK((bounds_box_flags(store, 1) & 4) && throws([&] { bounds_box_flags(store, 6); }));
    // A cyclic chain without the copy's node is reported instead of walked forever.
    fake.flags(2, bounds_copy);
    fake.buckets[2] = &fake.nodes[1];
    fake.nodes[0].next = &fake.nodes[1];
    CHECK(throws([&] { bounds_copies(store, 1); }));
    fake.flags(2, 0);
    fake.buckets[2] = nullptr;
    fake.nodes[0].next = nullptr;
    *reinterpret_cast<unsigned*>(store + 84) = 24;
    CHECK(throws([&] { bounds_entry(store, 0); }));
    // The pending world flush (0x143D7A478) is a busy state like a transition.
    std::uint8_t content[400]{};
    CHECK(busy_state(nullptr, 0, 0, 0, content, 1) == "a world flush is pending" &&
          busy_state(nullptr, 0, 0, 0, content, 0).empty());
}
// Fake fwMapDataStore with the native layout read by native_map_data.cpp.
struct FakeStore {
    Bytes store = Bytes(2048);
    std::vector<std::uint8_t> defs = std::vector<std::uint8_t>(48 * 4), valid{0, 0, 0, 0x80};
    std::vector<float> entities = std::vector<float>(32), streaming = std::vector<float>(32);
    std::vector<std::uint16_t> box = std::vector<std::uint16_t>(4);
    std::uint8_t* def(unsigned i) { return defs.data() + 48 * i; }
    FakeStore() {
        auto put = [&](std::size_t at, auto value) { std::memcpy(store.data() + at, &value, sizeof(value)); };
        put(64, defs.data());
        put(72, valid.data());
        put(80, 4u);
        put(84, 48u);
        put(232, entities.data());
        put(248, box.data());
        put(464, streaming.data());
        for (unsigned i = 0; i < 3; ++i) {
            *reinterpret_cast<std::uint32_t*>(def(i) + 12) = 0x100 + i;
            *reinterpret_cast<std::uint32_t*>(def(i) + 32) = 0x2800;
            *reinterpret_cast<std::uint16_t*>(def(i) + 36) = 1;
        }
        *reinterpret_cast<std::uint8_t**>(def(1) + 16) = def(0);
        *reinterpret_cast<std::uint8_t**>(def(2) + 16) = def(1);
        for (int k = 0; k < 3; ++k) {
            entities[8 + k] = -1.f;
            entities[12 + k] = 2.f;
            streaming[8 + k] = -3.f;
            streaming[12 + k] = 4.f;
        }
    }
};
void store_layout() {
    FakeStore fake;
    auto store = fake.store.data();
    auto child = read_definition(store, 1);
    CHECK(child.parent == 0x100 && child.flags == 0x2800 && child.content_flags == 1 && !child.swapped);
    CHECK(child.entities.min[0] == -1.f && child.entities.max[2] == 2.f && child.streaming.min[1] == -3.f &&
          child.streaming.max[0] == 4.f);
    CHECK(read_definition(store, 0).parent == 0);
    CHECK(!map_definition(store, 3) && !map_definition(store, 7) && throws([&] { read_definition(store, 3); }));
    CHECK(map_descendants(store, 0) == std::vector<unsigned>({1, 2}) &&
          map_descendants(store, 1) == std::vector<unsigned>({2}));
    CHECK(map_descendants(store, 2).empty());
    CHECK(map_depth(store, 0) == 0 && map_depth(store, 2) == 2);
    // Swap table record 2 (store+512+56): active byte, slots at +8/+12.
    store[512 + 56] = 1;
    *reinterpret_cast<unsigned*>(store + 512 + 56 + 12) = 1;
    CHECK(read_definition(store, 1).swapped && !read_definition(store, 2).swapped);
    store[512 + 56] = 0;
    CHECK(!read_definition(store, 1).swapped);
    fake.box[1] = 5;
    CHECK(box_flags(store, 1) == 5 && throws([&] { box_flags(store, 9); }));
    // Cyclic parents are rejected instead of walked forever.
    *reinterpret_cast<std::uint8_t**>(fake.def(0) + 16) = fake.def(2);
    CHECK(throws([&] { map_depth(store, 0); }));
    std::uint8_t content[400]{};
    int marker = 0;
    CHECK(busy_state(nullptr, 0, 0, 0, content).empty());
    CHECK(busy_state(&marker, 0, 0, 0, content).find("change set") != std::string::npos);
    CHECK(busy_state(nullptr, 7, 0, 0, content).find("island") != std::string::npos);
    CHECK(!busy_state(nullptr, 0, 1, 0, content).empty() && !busy_state(nullptr, 0, 0, 1, content).empty());
    CHECK(!busy_state(nullptr, 0, 0, 0, nullptr).empty());
    *reinterpret_cast<std::int32_t*>(content + 380) = 2;
    CHECK(busy_state(nullptr, 0, 0, 0, content).find("transition") != std::string::npos);
    // +385 is set once at core init and is never a busy signal; +384 & 7 is a pending loading screen.
    *reinterpret_cast<std::int32_t*>(content + 380) = 1;
    content[385] = 1;
    CHECK(busy_state(nullptr, 0, 0, 0, content).empty());
    content[384] = 0x08;
    CHECK(busy_state(nullptr, 0, 0, 0, content).empty());
    content[384] = 0x02;
    CHECK(busy_state(nullptr, 0, 0, 0, content).find("transition") != std::string::npos);
}
// A tiny world: map slots, a box streamer that owns flag 1 and reloads streamable selected maps.
struct World {
    struct Slot {
        std::uint32_t flags = 0;
        int refs = 0;
        bool resident = false, ignored = false, selected = true;
        int parent = -1;
    };
    // Collision slots: a copy depends on its source (dependant counter, flags bits 2-15) like _Proxy_N on the MLO .ybn.
    struct Bound {
        std::uint32_t flags = 0;
        int refs = 0;
        bool resident = false, ignored = false, selected = true, copy = false;
        int source = -1;
    };
    std::vector<Slot> slots;
    std::vector<Bound> bounds;
    std::vector<std::string> events;
    std::vector<unsigned> calls;  // render-done callback of each event
    unsigned call = 0;
    void note(std::string event) {
        events.push_back(std::move(event));
        calls.push_back(call);
    }
    std::uint64_t clock = 1000;
    std::string busy, owner, retire;
    bool bind_fails = false, reloads = true;
    unsigned retires = 0;
    void load(unsigned i) {
        auto& slot = slots[i];
        slot.flags = 1 | 0x10000;
        slot.refs = 1;
        slot.resident = true;
        if (slot.parent >= 0) slots[slot.parent].flags += 4;
    }
    // The box streamer requests a collision with required flag 1 (0x10000); a copy loads its source first.
    void load_bound(unsigned i) {
        auto& bound = bounds[i];
        bound.flags = 1 | 0x10000;
        bound.resident = true;
        if (bound.source >= 0) {
            auto& source = bounds[bound.source];
            if (!source.resident) {
                source.flags |= 1;
                source.resident = true;
            }
            source.flags += 4;
        }
    }
    // One frame (game update after a render-done callback): the box streamers drop their flag for ignored slots
    // and reload streamable selected ones.
    void frame() {
        clock += 100;
        ++call;
        for (unsigned i = 0; i < slots.size(); ++i) {
            auto& slot = slots[i];
            if (slot.ignored)
                slot.flags &= ~0x10000u;
            else if (reloads && slot.selected && !slot.resident)
                load(i);
        }
        for (unsigned i = 0; i < bounds.size(); ++i) {
            auto& bound = bounds[i];
            if (bound.ignored)
                bound.flags &= ~0x10000u;
            else if (reloads && bound.selected && !bound.resident)
                load_bound(i);
        }
    }
    StreamingState bound_state(unsigned i) const {
        const auto& b = bounds.at(i);
        return StreamingState{0x20000u | i, b.flags, b.refs, b.resident};
    }
    MapSwitch make(std::vector<MapSlot> order) {
        MapSwitch change;
        change.slots = std::move(order);
        change.busy = [this] { return busy; };
        change.state = [this](unsigned i) {
            const auto& s = slots.at(i);
            return StreamingState{0x10000u | i, s.flags, s.refs, s.resident};
        };
        change.ignored = [this](unsigned i) { return slots.at(i).ignored; };
        change.selected = [this](unsigned i) { return slots.at(i).selected; };
        change.set_ignored = [this](unsigned i, bool value) {
            slots.at(i).ignored = value;
            note(std::format("ignore {} {}", i, value));
        };
        change.remove = [this](unsigned i) {
            auto& slot = slots.at(i);
            if (slot.flags & owned_mask) throw std::runtime_error("removed a slot with foreign flags or dependants");
            if ((slot.flags & 3) == 1 && slot.refs != 1) throw std::runtime_error("removed a shared slot");
            slot.flags = 0;
            slot.refs = 0;
            slot.resident = false;
            if (slot.parent >= 0) slots[slot.parent].flags -= 4;
            note(std::format("remove {}", i));
        };
        change.owner = [this](unsigned) { return owner; };
        change.retire = [this] {
            ++retires;
            note("retire");
            return retire;
        };
        change.bind = [this](bool next) {
            note(std::format("bind {}", next));
            if (next && bind_fails) throw std::runtime_error("archive registration failed");
        };
        // Copies first, as the transaction orders them.
        for (unsigned i = 0; i < bounds.size(); ++i)
            if (bounds[i].copy) change.bounds.push_back({i, true});
        for (unsigned i = 0; i < bounds.size(); ++i)
            if (!bounds[i].copy) change.bounds.push_back({i, false});
        change.bound_state = [this](unsigned i) { return bound_state(i); };
        change.bound_ignored = [this](unsigned i) { return bounds.at(i).ignored; };
        change.bound_selected = [this](unsigned i) { return bounds.at(i).selected && !bounds.at(i).ignored; };
        change.set_bound_ignored = [this](unsigned i, bool value) {
            bounds.at(i).ignored = value;
            note(std::format("ignore bound {} {}", i, value));
        };
        // NativeStreaming::drain: remove only unreferenced slots without foreign flags or dependants.
        change.drain_bounds = [this](std::span<const unsigned> list) {
            bool ready = true;
            for (auto i : list) {
                auto& bound = bounds.at(i);
                if ((bound.flags & 3) && !bound.refs && !(bound.flags & 0xfbfffc)) {
                    bound.flags = 0;
                    bound.resident = false;
                    if (bound.source >= 0) bounds[bound.source].flags -= 4;
                    note(std::format("drain {} {}", bound.copy ? "copy" : "bound", i));
                }
                ready = bound_state(i).unloaded() && ready;
            }
            return ready;
        };
        change.now = [this] { return clock; };
        change.log = [](const std::string&) {};
        return change;
    }
};
std::size_t position(const std::vector<std::string>& events, std::string_view event) {
    auto found = std::find(events.begin(), events.end(), event);
    if (found == events.end()) throw std::runtime_error("missing event " + std::string(event));
    return static_cast<std::size_t>(found - events.begin());
}
std::size_t last(const std::vector<std::string>& events, std::string_view event) {
    auto found = std::find(events.rbegin(), events.rend(), event);
    if (found == events.rend()) throw std::runtime_error("missing event " + std::string(event));
    return static_cast<std::size_t>(events.rend() - found - 1);
}
// Map 0 loaded; collisions: 0 an interior copy of source 2 (both loaded), 1 a loaded ordinary .ybn, 2 the MLO source
// (never box-selected), 3 a grouped .ybn whose IPL is off (ignored by its owner), 4 an unloaded hi@ variant.
World collision_world() {
    World world;
    world.slots.resize(1);
    world.load(0);
    world.bounds.resize(5);
    world.bounds[0].copy = true;
    world.bounds[0].source = 2;
    world.bounds[2].selected = false;
    world.bounds[3].ignored = true;
    world.bounds[3].selected = false;
    world.bounds[4].selected = false;
    world.load_bound(0);
    world.load_bound(1);
    return world;
}
void collision_ordering() {
    auto world = collision_world();
    auto change = world.make({{0, 0}});
    unsigned calls = 0;
    while (!change.apply()) {
        world.frame();
        CHECK(++calls < 40);
    }
    const auto& e = world.events;
    // Maps unload and assets retire first; collisions are ignored only then (collision stays while maps unload).
    CHECK(position(e, "remove 0") < position(e, "retire") &&
          position(e, "retire") < position(e, "ignore bound 1 true"));
    CHECK(position(e, "ignore bound 0 true") < position(e, "ignore bound 1 true"));
    // At least one game update between the ignore bits and the first drain (the streamer drops flag 1 itself).
    CHECK(world.calls[position(e, "ignore bound 1 true")] < world.calls[position(e, "drain copy 0")]);
    // Interior copies before their source; drain and rebind in the same callback; assets re-retired before it.
    CHECK(position(e, "drain copy 0") < position(e, "drain bound 2") &&
          position(e, "drain bound 1") < position(e, "bind true"));
    CHECK(world.calls[last(e, "drain bound 2")] == world.calls[position(e, "bind true")]);
    CHECK(world.calls[last(e, "retire")] == world.calls[position(e, "bind true")] &&
          last(e, "retire") < position(e, "bind true"));
    // Bits restored exactly after the rebind and before the maps: the owner-ignored grouped slot 3 is left alone.
    CHECK(position(e, "bind true") < position(e, "ignore bound 1 false") &&
          position(e, "ignore bound 1 false") < position(e, "ignore 0 false"));
    CHECK(std::count(e.begin(), e.end(), "ignore bound 3 false") == 0 && world.bounds[3].ignored &&
          !world.bounds[1].ignored && !world.bounds[4].ignored);
    // Previously loaded collisions reload from the next generation (the copy brings its source back).
    CHECK(world.bounds[0].resident && world.bounds[1].resident && world.bounds[2].resident &&
          !world.bounds[4].resident);
    CHECK(std::count(e.begin(), e.end(), "bind true") == 1 && change.applied);
    // Rollback after a completed switch (a later consumer failed): the same steps against the previous generation.
    world.events.clear();
    world.calls.clear();
    calls = 0;
    while (!change.rollback()) {
        world.frame();
        CHECK(++calls < 40);
    }
    const auto& r = world.events;
    CHECK(position(r, "ignore 0 true") < position(r, "remove 0") &&
          position(r, "retire") < position(r, "ignore bound 1 true"));
    CHECK(position(r, "drain copy 0") < position(r, "drain bound 2") &&
          world.calls[last(r, "drain bound 2")] == world.calls[position(r, "bind false")]);
    CHECK(position(r, "bind false") < position(r, "ignore bound 1 false") &&
          position(r, "ignore bound 1 false") < position(r, "ignore 0 false"));
    CHECK(std::count(r.begin(), r.end(), "ignore bound 3 false") == 0 && world.bounds[3].ignored &&
          !world.bounds[0].ignored);
    world.frame();
    CHECK(world.bounds[1].resident && world.bounds[0].resident);
}
// The phase-2 bug: an unchanged resident .ybn of a rebound archive was only waited for ("is still loaded"), and the
// box streamer never drops its required flag for a slot it still selects, so the switch timed out.
void unchanged_collision_drained() {
    {
        World world;
        world.slots.resize(1);
        world.load(0);
        world.bounds.resize(1);
        world.load_bound(0);
        auto change = world.make({{0, 0}});
        change.bounds.clear();  // pre-phase-7: the .ybn was Archive::fixed
        auto retire = change.retire;
        change.retire = [&, retire] {
            auto r = retire();
            return world.bounds[0].resident ? std::string("a.rpf/d.ybn is still loaded") : r;
        };
        std::string error;
        for (int i = 0; i < 400 && error.empty(); ++i) {
            try {
                if (change.apply()) break;
            } catch (const std::exception& e) { error = e.what(); }
            world.frame();
        }
        CHECK(error.find("d.ybn is still loaded") != std::string::npos && world.bounds[0].resident);
        CHECK(change.rollback() && !world.slots[0].ignored);
    }
    World world;
    world.slots.resize(1);
    world.load(0);
    world.bounds.resize(1);
    world.load_bound(0);
    auto change = world.make({{0, 0}});
    unsigned calls = 0;
    while (!change.apply()) {
        world.frame();
        CHECK(++calls < 40);
    }
    CHECK(position(world.events, "drain bound 0") < position(world.events, "bind true") && world.bounds[0].resident &&
          !world.bounds[0].ignored);
}
void collision_waits() {
    {
        // A pending world flush (or another busy state) after the ignore step: nothing is drained or rebound meanwhile.
        auto world = collision_world();
        auto change = world.make({{0, 0}});
        unsigned calls = 0;
        while (std::count(world.events.begin(), world.events.end(), "ignore bound 1 true") == 0) {
            CHECK(!change.apply());
            world.frame();
            CHECK(++calls < 40);
        }
        world.busy = "a world flush is pending";
        for (int i = 0; i < 5; ++i) {
            CHECK(!change.apply());
            world.frame();
        }
        CHECK(std::count(world.events.begin(), world.events.end(), "drain bound 1") == 0 &&
              std::count(world.events.begin(), world.events.end(), "bind true") == 0);
        world.busy.clear();
        while (!change.apply()) {
            world.frame();
            CHECK(++calls < 60);
        }
        CHECK(position(world.events, "drain bound 1") < position(world.events, "bind true"));
    }
    {
        // A collision someone else references is never drained: timeout, then the bits come back (never bound).
        auto world = collision_world();
        world.bounds[1].refs = 1;
        auto change = world.make({{0, 0}});
        std::string error;
        for (int i = 0; i < 400 && error.empty(); ++i) {
            try {
                change.apply();
            } catch (const std::exception& e) { error = e.what(); }
            world.frame();
        }
        CHECK(error.find("collision slot 1 stays in use") != std::string::npos && world.bounds[1].resident);
        CHECK(std::count(world.events.begin(), world.events.end(), "bind true") == 0);
        CHECK(change.rollback() && !world.bounds[1].ignored && world.bounds[3].ignored && !world.slots[0].ignored);
        CHECK(std::count(world.events.begin(), world.events.end(), "ignore bound 3 false") == 0);
    }
    {
        // A populated interior keeps its copy requested (flag 0x40): the source is not drained either.
        auto world = collision_world();
        world.bounds[0].flags |= 0x40;
        auto change = world.make({{0, 0}});
        std::string error;
        for (int i = 0; i < 400 && error.empty(); ++i) {
            try {
                change.apply();
            } catch (const std::exception& e) { error = e.what(); }
            world.frame();
        }
        CHECK(error.find("interior collision copy 0 stays in use") != std::string::npos);
        CHECK(std::count(world.events.begin(), world.events.end(), "drain bound 2") == 0 && world.bounds[2].resident);
        CHECK(change.rollback());
    }
    {
        // An owner (REQUEST_IPL) clears a bit SandLoader set: its choice is kept at restore.
        auto world = collision_world();
        auto change = world.make({{0, 0}});
        unsigned calls = 0;
        while (std::count(world.events.begin(), world.events.end(), "ignore bound 4 true") == 0) {
            change.apply();
            world.frame();
            CHECK(++calls < 40);
        }
        world.bounds[4].ignored = false;
        while (!change.apply()) {
            world.frame();
            CHECK(++calls < 60);
        }
        CHECK(std::count(world.events.begin(), world.events.end(), "ignore bound 4 false") == 0 &&
              !world.bounds[4].ignored);
    }
    {
        // A collision whose stock box the streamer no longer selects need not reload (grace), like maps.
        auto world = collision_world();
        world.reloads = false;
        auto change = world.make({{0, 0}});
        unsigned calls = 0;
        while (std::count(world.events.begin(), world.events.end(), "bind true") == 0) {
            change.apply();
            world.frame();
            CHECK(++calls < 40);
        }
        world.slots[0].selected = false;
        world.bounds[0].selected = false;
        world.bounds[1].selected = false;
        CHECK(!change.apply());
        world.clock += MapSwitch::reload_grace;
        CHECK(change.apply());
        // Still selected and never reloading: timeout names the collision slot.
        auto stuck = collision_world();
        stuck.reloads = false;
        stuck.slots[0].selected = false;
        auto next = stuck.make({{0, 0}});
        calls = 0;
        while (std::count(stuck.events.begin(), stuck.events.end(), "bind true") == 0) {
            next.apply();
            stuck.frame();
            CHECK(++calls < 40);
        }
        stuck.clock += MapSwitch::reload_timeout + 1;
        std::string error;
        try {
            next.apply();
        } catch (const std::exception& e) { error = e.what(); }
        CHECK(error.find("collision slot") != std::string::npos && error.find("did not reload") != std::string::npos);
        stuck.reloads = true;
        calls = 0;
        while (!next.rollback()) {
            stuck.frame();
            CHECK(++calls < 40);
        }
        CHECK(position(stuck.events, "bind false") > position(stuck.events, "bind true") && !stuck.bounds[1].ignored);
    }
    {
        // Rebind failure: rollback drains again before the previous sources are bound.
        auto world = collision_world();
        world.bind_fails = true;
        auto change = world.make({{0, 0}});
        bool failed = false;
        for (int i = 0; i < 40 && !failed; ++i) {
            try {
                change.apply();
            } catch (const std::exception&) { failed = true; }
            world.frame();
        }
        CHECK(failed);
        unsigned calls = 0;
        while (!change.rollback()) {
            world.frame();
            CHECK(++calls < 40);
        }
        CHECK(world.calls[last(world.events, "retire")] == world.calls[position(world.events, "bind false")]);
        CHECK(!world.bounds[1].ignored && world.bounds[3].ignored);
    }
}
void switch_ordering() {
    // Parent 0 with loaded child 1 (deepest first); slot 2 is unloaded and was ignored (script map).
    World world;
    world.slots.resize(3);
    world.slots[1].parent = 0;
    world.load(0);
    world.load(1);
    world.slots[2].ignored = true;
    world.slots[2].selected = false;
    auto change = world.make({{1, 1}, {0, 0}, {2, 0}});
    CHECK(!change.apply());
    CHECK(world.slots[0].ignored && world.slots[1].ignored && world.slots[2].ignored && world.slots[0].resident);
    // The streamer still owns flag 1: nothing is removed until it drops it itself.
    CHECK(!change.apply() && world.slots[0].resident && world.slots[1].resident);
    world.frame();
    unsigned calls = 0;
    while (!change.apply()) {
        world.frame();
        CHECK(++calls < 20);
    }
    const auto& e = world.events;
    CHECK(position(e, "remove 1") < position(e, "remove 0"));
    CHECK(position(e, "remove 0") < position(e, "retire") && position(e, "retire") < position(e, "bind true"));
    CHECK(position(e, "bind true") < position(e, "ignore 0 false"));
    // At least four frames between the last removal and asset retirement (draw-list refs).
    CHECK(position(e, "retire") >= position(e, "remove 0") + 1 && world.retires >= 1);
    CHECK(!world.slots[0].ignored && !world.slots[1].ignored && world.slots[2].ignored);
    CHECK(world.slots[0].resident && world.slots[1].resident);
    CHECK(std::count(e.begin(), e.end(), "bind true") == 1 && std::count(e.begin(), e.end(), "bind false") == 0);
    CHECK(change.apply() && change.rollback() == false);
}
void switch_waits_for_retirement() {
    World world;
    world.slots.resize(1);
    world.load(0);
    auto change = world.make({{0, 0}});
    // A member still in use keeps the switch waiting, then times out with the blocker.
    world.retire = "a.rpf/b.ydr is still in use";
    change.apply();
    world.frame();
    unsigned frames_before_retire = 0;
    while (world.retires == 0) {
        CHECK(!change.apply());
        world.frame();
        ++frames_before_retire;
        CHECK(frames_before_retire < 10);
    }
    CHECK(frames_before_retire >= MapSwitch::retire_frames - 1);
    for (int i = 0; i < 3; ++i) {
        CHECK(!change.apply());
        world.frame();
    }
    CHECK(world.retires >= 4 && !world.slots[0].resident);
    world.clock += MapSwitch::unload_timeout;
    bool timed_out = false;
    try {
        change.apply();
    } catch (const std::runtime_error& error) {
        timed_out = std::string(error.what()).find("b.ydr") != std::string::npos;
    }
    CHECK(timed_out && std::count(world.events.begin(), world.events.end(), "bind true") == 0);
    CHECK(throws([&] { change.apply(); }));
    // Never bound: rollback only restores streamability; the streamer reloads the map itself.
    CHECK(change.rollback() && !world.slots[0].ignored && change.rollback());
    world.frame();
    CHECK(world.slots[0].resident);
}
void switch_rollback_after_bind() {
    World world;
    world.slots.resize(1);
    world.load(0);
    auto change = world.make({{0, 0}});
    world.reloads = false;
    world.slots[0].selected = true;
    unsigned calls = 0;
    while (std::count(world.events.begin(), world.events.end(), "bind true") == 0) {
        change.apply();
        world.frame();
        CHECK(++calls < 20);
    }
    // The new map never reloads although the streamer selects it: timeout, then full rollback.
    world.clock += MapSwitch::reload_timeout + 1;
    CHECK(throws([&] { change.apply(); }));
    world.reloads = true;
    world.frame();  // the old content may already be streaming back in
    calls = 0;
    while (!change.rollback()) {
        world.frame();
        CHECK(++calls < 30);
    }
    const auto& e = world.events;
    auto rebound = position(e, "bind false");
    CHECK(rebound > position(e, "bind true"));
    CHECK(std::count(e.begin() + static_cast<std::ptrdiff_t>(position(e, "bind true")), e.end(),
                     std::string("remove 0")) >= 1);
    CHECK(!world.slots[0].ignored);
    world.frame();
    CHECK(world.slots[0].resident);
}
// Existing interiors (case ii): nothing is touched while one is in use; removal waits for it too.
void switch_waits_for_interiors() {
    World world;
    world.slots.resize(2);
    world.load(0);
    world.load(1);
    auto change = world.make({{1, 0}, {0, 0}});
    std::string in_use = "you are too close to the interior";
    change.ready = [&] { return in_use; };
    CHECK(!change.apply() && change.waiting == in_use && world.events.empty() && !change.touched);
    world.clock += MapSwitch::pending_timeout / 2;
    CHECK(!change.apply() && world.events.empty());
    world.clock += MapSwitch::pending_timeout;
    auto timed_out = false;
    try {
        change.apply();
    } catch (const std::runtime_error& e) {
        timed_out = std::string(e.what()).find("nothing was changed") != std::string::npos;
    }
    CHECK(timed_out && change.rollback() && world.events.empty());
    // Free from the start, then the player walks up while maps unload: the held slot is not removed meanwhile.
    World again;
    again.slots.resize(2);
    again.load(0);
    again.load(1);
    auto next = again.make({{1, 0}, {0, 0}});
    std::string held;
    next.ready = [] { return std::string(); };
    next.hold = [&](unsigned slot) { return slot == 0 ? held : std::string(); };
    CHECK(!next.apply() && next.touched && next.waiting.empty());
    held = "the interior is loaded (you or the camera are nearby)";
    again.frame();
    for (int i = 0; i < 5; ++i) {
        CHECK(!next.apply());
        again.frame();
    }
    CHECK(again.slots[0].resident && !again.slots[1].resident);
    CHECK(std::count(again.events.begin(), again.events.end(), "remove 0") == 0);
    held.clear();
    unsigned calls = 0;
    while (!next.apply()) {
        again.frame();
        CHECK(++calls < 30);
    }
    CHECK(position(again.events, "remove 1") < position(again.events, "remove 0") &&
          position(again.events, "remove 0") < position(again.events, "bind true"));
    // A hold that never clears times out with its reason and restores everything.
    World stuck;
    stuck.slots.resize(1);
    stuck.load(0);
    auto blocked = stuck.make({{0, 0}});
    blocked.hold = [](unsigned) { return std::string("you are inside the interior"); };
    blocked.apply();
    stuck.frame();
    blocked.apply();
    stuck.clock += MapSwitch::unload_timeout + 1;
    std::string reason;
    try {
        blocked.apply();
    } catch (const std::runtime_error& e) { reason = e.what(); }
    CHECK(reason.find("you are inside the interior") != std::string::npos && blocked.rollback() &&
          !stuck.slots[0].ignored);
    CHECK(std::count(stuck.events.begin(), stuck.events.end(), "remove 0") == 0);
}
void switch_refusals() {
    {
        World world;
        world.slots.resize(1);
        world.load(0);
        world.busy = "an island switch is pending";
        auto change = world.make({{0, 0}});
        CHECK(throws([&] { change.apply(); }) && world.events.empty() && change.rollback() && world.events.empty());
    }
    {
        World world;
        world.slots.resize(1);
        world.load(0);
        world.owner = "is a script-managed IPL map";
        auto change = world.make({{0, 0}});
        CHECK(throws([&] { change.apply(); }) && world.events.empty() && change.rollback());
    }
    {
        World world;
        world.slots.resize(1);
        world.load(0);
        world.bind_fails = true;
        auto change = world.make({{0, 0}});
        bool failed = false;
        for (int i = 0; i < 20 && !failed; ++i) {
            try {
                change.apply();
            } catch (const std::exception&) { failed = true; }
            world.frame();
        }
        CHECK(failed);
        unsigned calls = 0;
        while (!change.rollback()) {
            world.frame();
            CHECK(++calls < 30);
        }
        CHECK(position(world.events, "bind false") > position(world.events, "bind true"));
    }
    {
        // Grace: a map the streamer no longer selects need not reload.
        World world;
        world.slots.resize(1);
        world.load(0);
        world.reloads = false;
        auto change = world.make({{0, 0}});
        unsigned calls = 0;
        while (std::count(world.events.begin(), world.events.end(), "bind true") == 0) {
            change.apply();
            world.frame();
            CHECK(++calls < 20);
        }
        world.slots[0].selected = false;
        CHECK(!change.apply());
        world.clock += MapSwitch::reload_grace;
        CHECK(change.apply());
    }
    {
        // A script activating a slot during the switch keeps its choice; others restore exactly.
        World world;
        world.slots.resize(2);
        world.load(0);
        world.slots[1].ignored = true;
        world.slots[1].selected = false;
        auto change = world.make({{0, 0}, {1, 0}});
        change.apply();
        world.slots[1].ignored = false;
        CHECK(change.rollback() && !world.slots[1].ignored && !world.slots[0].ignored);
    }
    {
        // A shared or foreign-requested slot is never removed; the switch times out instead.
        World world;
        world.slots.resize(1);
        world.load(0);
        world.slots[0].refs = 2;
        auto change = world.make({{0, 0}});
        for (int i = 0; i < 5; ++i) {
            CHECK(!change.apply());
            world.frame();
        }
        CHECK(world.slots[0].resident);
        world.clock += MapSwitch::unload_timeout;
        CHECK(throws([&] { change.apply(); }) && change.rollback());
    }
}
}  // namespace
int main(int argc, char** argv) {
    try {
        files_and_plans();
        collision_plans();
        collision_checks(argc > 1 ? fs::path(argv[1]) : fs::path());
        bounds_layout();
        store_layout();
        switch_ordering();
        switch_waits_for_retirement();
        switch_rollback_after_bind();
        switch_refusals();
        switch_waits_for_interiors();
        collision_ordering();
        unchanged_collision_drained();
        collision_waits();
        std::cout << "native map transaction tests passed (maps, interiors, collisions)\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << "\n";
        return 1;
    }
}
