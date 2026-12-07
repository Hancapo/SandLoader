// Live DLC map change-set game side without the game: the hook predicates (session-init / replay skip of disabled
// packs, loading-screen suppression scoped to SandLoader's own calls), the pack record layout, the area rule, the
// spinner text and the per-frame switch (spinner on -> one change set per frame -> verify -> publish -> settle ->
// spinner off) with fake natives: pending, timeout, a blocker during the spinner lead, failure + restore, rollback
// after a failed save, and the guard fallback (restart-only).
#include "game/native_change_sets.cpp"
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
using namespace sandloader;
using namespace sandloader::native_change_sets;
namespace {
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
constexpr std::uint32_t goat = 0x8002c40e, interiors = 0x4bba0835, world_set = 0x34908277, other_pack = 0x11112222;

// A fake pack record (288 bytes): +128 name hash, +152/+160 groups, +264/+272 applied {group,set} pairs.
struct Record {
    std::array<std::uint8_t, 288> bytes{};
    std::vector<std::uint32_t> sp_sets{interiors, world_set};
    std::array<std::uint8_t, 48> groups{};
    std::vector<std::uint32_t> applied_pairs;
    explicit Record(std::uint32_t hash) {
        put(bytes.data() + 128, hash);
        put<std::uint32_t>(groups.data(), live_change_sets::group_startup);
        put<std::uint32_t>(groups.data() + 24, group_map_sp);
        put(groups.data() + 32, sp_sets.data());
        put<std::uint16_t>(groups.data() + 40, 2);
        put(bytes.data() + 152, groups.data());
        put<std::uint16_t>(bytes.data() + 160, 2);
        sync();
    }
    void sync() {
        put(bytes.data() + 264, applied_pairs.data());
        put<std::uint16_t>(bytes.data() + 272, static_cast<std::uint16_t>(applied_pairs.size() / 2));
    }
    void apply(std::uint32_t set) {
        applied_pairs.push_back(group_map_sp);
        applied_pairs.push_back(set);
        sync();
    }
    void revert(std::uint32_t set) {
        for (std::size_t i = 0; i < applied_pairs.size(); i += 2)
            if (applied_pairs[i + 1] == set) {
                applied_pairs.erase(applied_pairs.begin() + i, applied_pairs.begin() + i + 2);
                break;
            }
        sync();
    }
};
void record_layout() {
    // NativeChangeSets reads only the record itself for these two (no manager needed).
    NativeChangeSets game(nullptr);
    Record r(goat);
    CHECK((game.group_sets(r.bytes.data(), group_map_sp) == std::vector<std::uint32_t>{interiors, world_set}));
    CHECK(game.group_sets(r.bytes.data(), live_change_sets::group_map).empty());
    CHECK(!game.applied(r.bytes.data(), group_map_sp, interiors));
    r.apply(interiors);
    CHECK(game.applied(r.bytes.data(), group_map_sp, interiors) &&
          !game.applied(r.bytes.data(), group_map_sp, world_set));
    CHECK(!game.applied(r.bytes.data(), live_change_sets::group_map, interiors));
    r.revert(interiors);
    CHECK(!game.applied(r.bytes.data(), group_map_sp, interiors));
}
void hook_predicates() {
    Record disabled(goat), enabled_pack(other_pack);
    set_enabled(goat, false);
    set_enabled(other_pack, true);
    std::uint32_t sp = group_map_sp, mp = live_change_sets::group_map, startup = live_change_sets::group_startup;
    // The game's own calls (session init 0xC25D9B, ON_ENTER_SP, MountPacks, replay sync): disabled + GROUP_MAP_SP skipped.
    CHECK(!allow_execute_tracked(disabled.bytes.data(), &sp) && skip(goat, group_map_sp));
    CHECK(allow_execute_tracked(disabled.bytes.data(), &mp) && allow_execute_tracked(disabled.bytes.data(), &startup));
    CHECK(allow_execute_tracked(enabled_pack.bytes.data(), &sp));
    CHECK(allow_execute_tracked(nullptr, &sp) && allow_execute_tracked(disabled.bytes.data(), nullptr));
    // The game's own loading screens (save load, MP transition, replay) are never touched.
    auto before = OwnCall::suppressed();
    CHECK(allow_loading_screen() && OwnCall::suppressed() == before);
    {
        // SandLoader's call: the disabled pack's set passes and its change set's loading screen is skipped.
        OwnCall own;
        CHECK(OwnCall::active() && allow_execute_tracked(disabled.bytes.data(), &sp) && !skip(goat, group_map_sp));
        CHECK(!allow_loading_screen() && OwnCall::suppressed() == before + 1);
        {
            OwnCall nested;
            CHECK(!allow_loading_screen());
        }
        CHECK(OwnCall::active());
    }
    CHECK(!OwnCall::active() && allow_loading_screen() && OwnCall::suppressed() == before + 2);
    // A session init after the switch: what the game executes per pack follows the published state.
    auto session_init = [&](std::vector<Record*> packs) {
        std::vector<std::uint32_t> executed;
        for (auto* pack : packs)
            for (auto set : pack->sp_sets) {
                std::uint32_t group = group_map_sp;
                if (!allow_execute_tracked(pack->bytes.data(), &group)) continue;  // tracked_hook returns early
                executed.push_back(set);
                pack->apply(set);
            }
        return executed;
    };
    CHECK((session_init({&disabled, &enabled_pack}) == std::vector<std::uint32_t>{interiors, world_set}) &&
          disabled.applied_pairs.empty());
    set_enabled(goat, true);
    Record again(goat);
    CHECK(session_init({&again}).size() == 2 && enabled(goat));
    set_enabled(other_pack, false);
    set_enabled(goat, false);
    CHECK(!enabled(goat) && !enabled(other_pack));
    set_enabled(goat, true);
    set_enabled(other_pack, true);
}
void texts_and_area() {
    CHECK(spinner_text("Applying The Goat Rubuso\xe2\x80\xa6") == "Applying The Goat Rubuso\xe2\x80\xa6");
    std::string long_name =
        "Applying " + std::string(50, 'x') + "\xc3\xa9\xc3\xa9\xc3\xa9";  // 65 bytes; byte 60 is inside a 2-byte char
    auto cut = spinner_text(long_name);
    CHECK(cut.size() <= 63 && cut.ends_with("\xe2\x80\xa6"));
    auto body = cut.substr(0, cut.size() - 3);
    CHECK(body == long_name.substr(0, 59));  // cut before the character, never inside it
}
// The pack in a fake game: applied sets, spinner, streaming, clock; every operation is recorded in order.
struct Game {
    Record record{goat};
    std::vector<std::string> events;
    std::uint64_t clock = 1000;
    std::string blocked;
    bool shown = false, idle = true, published_on = false, published = false, fail_set = false,
         suppression_seen = false;
    std::optional<bool> overlay_problem;  // verify(): stacked overlay
    unsigned count(std::string_view prefix) const {
        return static_cast<unsigned>(
            std::count_if(events.begin(), events.end(), [&](const std::string& e) { return e.starts_with(prefix); }));
    }
    std::size_t at(std::string_view prefix) const {
        for (std::size_t i = 0; i < events.size(); ++i)
            if (events[i].starts_with(prefix)) return i;
        return events.size();
    }
    // A change-set call as the game runs it: BeginChangeSetLoadingScreen is reached (and skipped under OwnCall).
    void game_call(std::uint32_t set, bool on) {
        OwnCall own;
        suppression_seen = !allow_loading_screen();
        if (on && fail_set && set == world_set) {
            events.push_back("execute-noop " + std::to_string(set));
            return;
        }
        if (on)
            record.apply(set);
        else
            record.revert(set);
        events.push_back(std::string(on ? "execute " : "revert ") + std::to_string(set));
        clock += 900;  // the main thread is blocked while the area is torn down and rebuilt
    }
    ChangeSetSwitch make(bool on) {
        ChangeSetSwitch s;
        s.sets = {{interiors, "THE_GOAT_UPDATE_INTERIORS"}, {world_set, "THE_GOAT_UPDATE_WORLD"}};
        s.on = on;
        s.label = "The Goat Rubuso";
        NativeChangeSets view(nullptr);
        s.blocker = [this] { return blocked; };
        s.applied = [this, view](std::uint32_t set) { return view.applied(record.bytes.data(), group_map_sp, set); };
        s.execute = [this](std::uint32_t set) { game_call(set, true); };
        s.revert = [this](std::uint32_t set) { game_call(set, false); };
        s.verify = [this, view](bool value) -> std::string {
            for (auto set : record.sp_sets)
                if (view.applied(record.bytes.data(), group_map_sp, set) != value) return "set mismatch";
            if (value && overlay_problem && *overlay_problem) return "vb_09_0.ybn is served by another archive";
            return {};
        };
        s.spinner_on = [this](const std::string& text) {
            events.push_back("spinner on " + text);
            shown = false;
        };
        s.spinner_off = [this] { events.push_back("spinner off"); };
        s.spinner_shown = [this] { return shown; };
        s.settled = [this] { return idle; };
        s.publish = [this](bool value) {
            published = true;
            published_on = value;
            events.push_back(std::string("publish ") + (value ? "on" : "off"));
        };
        s.finish = [this] { events.push_back("finish"); };
        s.now = [this] { return clock; };
        s.log = [this](const std::string& line) { events.push_back("log " + line); };
        return s;
    }
};
void switch_on_order() {
    Game game;
    auto s = game.make(true);
    s.frame();  // requested, nothing blocks: spinner on
    CHECK(game.count("spinner on Applying The Goat Rubuso\xe2\x80\xa6") == 1 &&
          s.phase == ChangeSetSwitch::Phase::lead && !s.touched);
    s.frame();  // the spinner must be on screen before the main thread freezes
    CHECK(!game.count("execute"));
    game.shown = true;
    game.clock += ChangeSetSwitch::lead_min;
    s.frame();  // first change set only (one per frame)
    CHECK(game.count("execute") == 1);
    CHECK(game.events[game.at("execute")] == "execute " + std::to_string(interiors) && game.suppression_seen);
    s.frame();  // second change set
    CHECK(game.count("execute") == 2 && game.events[game.at("execute") + 1].starts_with("log SL424"));
    CHECK(!game.published);
    s.frame();  // verify, publish, Replay_ResetRecordState(0)
    CHECK(game.published && game.published_on && game.count("finish") == 1 &&
          s.phase == ChangeSetSwitch::Phase::settle);
    game.idle = false;
    s.frame();
    game.clock += ChangeSetSwitch::settle_min;
    s.frame();
    CHECK(!s.applied_ok() && !game.count("spinner off"));  // streaming around the player still busy
    game.idle = true;
    s.frame();
    CHECK(s.applied_ok() && game.count("spinner off") == 1);
    // Order: spinner on < execute interiors < execute world < publish < finish < spinner off.
    auto on = game.at("spinner on"), first = game.at("execute " + std::to_string(interiors)),
         second = game.at("execute " + std::to_string(world_set));
    CHECK(on < first && first < second && second < game.at("publish on") && game.at("publish on") < game.at("finish") &&
          game.at("finish") < game.at("spinner off"));
    CHECK(game.count("log SL423") == 1 && game.count("log SL428") == 1 && game.count("log SL424") == 2 &&
          game.count("log SL425") == 2);
    // Rollback (Enabled could not be saved): reverted again, last set first, the hook state follows.
    s.request_rollback();
    s.frame();
    CHECK(game.count("spinner on Restoring") == 1 &&
          game.events.back() == "log SL426 LIVE CHANGESET restored change set " + std::format("{:#010x}", world_set));
    s.frame();
    s.frame();
    CHECK(s.restored() && game.record.applied_pairs.empty() && !game.published_on && game.count("spinner off") == 2);
    CHECK(game.at("revert " + std::to_string(world_set)) < game.at("revert " + std::to_string(interiors)));
}
void switch_off_order() {
    Game game;
    game.record.apply(interiors);
    game.record.apply(world_set);
    auto s = game.make(false);
    s.frame();
    game.shown = true;
    game.clock += ChangeSetSwitch::lead_min;
    s.frame();
    s.frame();
    s.frame();
    CHECK(game.record.applied_pairs.empty() && game.published && !game.published_on &&
          game.count("spinner on Removing") == 1);
    CHECK(game.at("revert " + std::to_string(interiors)) <
          game.at("revert " + std::to_string(world_set)));  // setup2.xml order
    game.clock += ChangeSetSwitch::settle_min;
    s.frame();
    CHECK(s.applied_ok() && game.count("spinner off") == 1);
    // Already in the target state (e.g. the hook kept it off): nothing executed, still published and verified.
    Game same;
    auto t = same.make(false);
    t.frame();
    same.shown = true;
    same.clock += ChangeSetSwitch::lead_min;
    t.frame();
    CHECK(!same.count("revert") && same.published && t.phase == ChangeSetSwitch::Phase::settle && !t.touched);
}
void pending_and_timeout() {
    Game game;
    game.blocked = "the game is busy (an island switch is pending)";
    auto s = game.make(true);
    s.frame();
    CHECK(s.phase == ChangeSetSwitch::Phase::waiting && s.waiting == game.blocked && !game.count("spinner") &&
          !s.touched);
    game.clock += ChangeSetSwitch::pending_timeout / 2;
    s.frame();
    CHECK(!s.failed && !game.count("execute"));
    game.clock += ChangeSetSwitch::pending_timeout;
    s.frame();
    CHECK(s.failed && s.restored() && s.error.find("timed out") != std::string::npos &&
          s.error.find("nothing was changed") != std::string::npos);
    CHECK(!game.count("execute") && !game.count("spinner") && !game.published);
    // The player walks into the area while the spinner leads in: spinner off, waiting again, nothing touched.
    Game walk;
    auto w = walk.make(true);
    w.frame();
    walk.blocked = "leave the interior ruby_the_goat_bar_milo";
    walk.shown = true;
    walk.clock += ChangeSetSwitch::lead_max;
    w.frame();
    CHECK(w.phase == ChangeSetSwitch::Phase::waiting && walk.count("spinner off") == 1 && !walk.count("execute"));
    walk.blocked.clear();
    w.frame();
    CHECK(w.phase == ChangeSetSwitch::Phase::lead && walk.count("spinner on") == 2);
    // The spinner never reports shown: the lead still ends after lead_max.
    walk.shown = false;
    walk.clock += ChangeSetSwitch::lead_max;
    w.frame();
    CHECK(walk.count("execute") == 1);
    // Withdrawn before anything changed: no restore work.
    Game withdrawn;
    withdrawn.blocked = "the game is busy (a loading screen is showing)";
    auto x = withdrawn.make(true);
    x.frame();
    x.request_rollback();
    x.frame();
    CHECK(x.restored() && !withdrawn.count("execute") && !withdrawn.count("revert"));
}
void failure_restores() {
    Game game;
    game.fail_set = true;  // THE_GOAT_UPDATE_WORLD refused by the game (conditions, associated map)
    auto s = game.make(true);
    s.frame();
    game.shown = true;
    game.clock += ChangeSetSwitch::lead_min;
    s.frame();
    s.frame();
    CHECK(s.failed && s.phase == ChangeSetSwitch::Phase::restoring &&
          s.error.find("THE_GOAT_UPDATE_WORLD did not apply") != std::string::npos);
    CHECK(game.count("log ERROR SL499") == 1 && game.count("spinner on Restoring") == 1);
    s.frame();
    s.frame();
    CHECK(s.restored() && game.record.applied_pairs.empty() && game.published && !game.published_on &&
          game.count("spinner off") == 1);
    CHECK(game.count("revert " + std::to_string(interiors)) == 1 && !game.count("revert " + std::to_string(world_set)));
    // Verification failure after both sets (another archive stacked on the overlay): restored as well.
    Game stacked;
    stacked.overlay_problem = true;
    auto t = stacked.make(true);
    t.frame();
    stacked.shown = true;
    stacked.clock += ChangeSetSwitch::lead_min;
    t.frame();
    t.frame();
    t.frame();
    CHECK(t.failed && t.error.find("served by another archive") != std::string::npos);
    t.frame();
    t.frame();
    t.frame();
    CHECK(t.restored() && stacked.record.applied_pairs.empty());
    // An exception from a native wrapper (layout check) before anything changed fails without touching the game.
    Game broken;
    auto u = broken.make(true);
    u.applied = [](std::uint32_t) -> bool {
        throw std::runtime_error("the pack's applied change-set list is invalid");
    };
    u.frame();
    broken.shown = true;
    broken.clock += ChangeSetSwitch::lead_min;
    u.frame();
    CHECK(u.failed && u.restored() && broken.count("spinner off") == 1 && !broken.count("execute"));
}
void guards_and_fallback() {
    CHECK(!unsupported(nullptr).empty());
    std::vector<std::uint8_t> not_the_game(4096);
    CHECK(unsupported(not_the_game.data()) == "function RVA 4d9aa0 differs");
    CHECK(!armed());
    std::vector<std::string> lines;
    Trace trace([&](std::string_view line) { lines.emplace_back(line); });
    Discovery none;
    CHECK(!arm(fs::path("C:/missing/GTA5_Enhanced.exe"), none, trace) && unavailable() == "no live DLC map packs" &&
          lines.empty());
    Discovery qualifying;
    LiveChangeSetPackage package;
    package.mod_id = "the_goat";
    package.pack = "the_goat";
    package.archive = "update/x64/dlcpacks/the_goat/dlc.rpf";
    package.name_hash = goat;
    package.sets = {{"THE_GOAT_UPDATE_INTERIORS", interiors, {}, true}};
    qualifying.live_change_sets.push_back(package);
    // Not the supported executable (any guard mismatch behaves the same): WARN SL497, rows restart-only.
    char self[MAX_PATH]{};
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    CHECK(!arm(fs::path(self), qualifying, trace) && !armed());
    CHECK(lines.size() == 1 && lines[0].starts_with("WARN SL497 LIVE CHANGESET switching disabled") &&
          !unavailable().empty());
    auto error = error_of([&] { NativeChangeSetTransaction t(not_the_game.data(), package, "The Goat", true, trace); });
    CHECK(error.starts_with(
        "Restart required: update/x64/dlcpacks/the_goat/dlc.rpf: live DLC map switching is unavailable (SL497: "));
    // Without an armed hook nothing runs per frame.
    run_frame();
}
}  // namespace
int main() {
    try {
        record_layout();
        hook_predicates();
        texts_and_area();
        switch_on_order();
        switch_off_order();
        pending_and_timeout();
        failure_restores();
        guards_and_fallback();
        std::cout << "native change-set tests passed (record layout, hook predicates, loading-screen scope, area, "
                     "switch order, pending, restore, SL497 fallback)\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << "\n";
        return 1;
    }
}
