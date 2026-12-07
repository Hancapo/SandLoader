#include "native_change_sets.hpp"
#include "native_archive.hpp"
#include "core/native_ui.hpp"
#include "sandloader/map_data.hpp"
#include <windows.h>
#include <MinHook.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>

namespace sandloader::native_change_sets {
namespace {
using live_change_sets::group_map_sp;
struct Guard {
    std::size_t rva, size;
    const char* sha;
};
// Hooked and called game functions, with whole-body SHA-256 guards.
constexpr std::array guards{
    // Hooked.
    Guard{0x4d9aa0, 1285,
          "f36f71ae5d7578ac6ae8f6c822ea32fbd37bfb93f756fb9183173cfe212044f4"},  // Game_DeferredMapUpdate (pre-hook)
    Guard{
        0xc272a0, 516,
        "1d5c0fb10b6502a3cb7b3c6ce454fac4c22483943a66b30100cfb4ddbff00c9d"},  // ExecuteChangeSetTracked (gate; called)
    Guard{0xc27740, 1849,
          "05cf23e451c07a5072d15d8dccf470b9cdf918eaa45f0a60b89cddebb1ed0cb3"},  // ExecuteChangeSet (replay gate)
    Guard{
        0xc276b0, 129,
        "be7517fcdf919e0a4aa96329ff90c277f8f60a47489674f1a602af14ac7a853d"},  // BeginChangeSetLoadingScreen (suppressed)
    // Called.
    Guard{0xc274b0, 509, "249b8c4e0bfd16891b9c3003057a3605d360f596f5b299c6d43939679bca6b37"},  // RevertChangeSetTracked
    Guard{0x783a80, 182,
          "959ea2acd4c2a876dceffde309113c754ea3569154f86930a0ce6f8cb06c4fa6"},  // Replay_ResetRecordState
    Guard{0x1818e80, 208, "bba9d9731508d8fcb1b6e617e21db85d6119cc5cb4d763c1aa6272198a7bd78f"},  // BusySpinner_On
    Guard{0x18186a0, 45, "eba89811b0d734c2fd35c184d892f14e40a7d314729bc45500c1fcabe7d4da94"},   // BusySpinner_Off
    Guard{0x1818f50, 8, "20ffbeaac0ad4e0afe88fc336c0f8e578ccfb722633a9faf67aca719487de688"},    // BusySpinner_IsShown
    Guard{0x160d10, 24, "99d8d7ad20134e97e88f5cfa15504986371979ae164df0b93df3d809ba2b2e34"},    // ScreenFade_IsFadedIn
    Guard{0x530640, 11, "c2c580848a2371d5cc6e2c7c7632a7dc5c443846611d057c46111e4ea93c89d4"},  // LoadingScreens_IsActive
    // Relied upon (behaviour the design assumes).
    Guard{0xc26ff0, 680,
          "22ccfe986aeefc54373b42f1ce79f29044f99deabbde9a26f671f02fee56c616"},  // Pack_GetGroupChangeSets
    Guard{0xc27e80, 1093, "0c714c3edccca5e61a1a54df28be9f295a7059d0a5fe9198623b67007c1e4f24"},  // RevertChangeSet
    Guard{0xc2f090, 622,
          "b13e5b7fd0104aa895230346ee6f22ef072a2a622dc58411dec6b6a2b4e4e632"},  // Pack_RecordAppliedChangeSet
    Guard{0xc2d560, 1580,
          "e55e49978cd89748417b6d761c5dec9b5739092caa7eaafb5ff46a3bd1b1c6b2"},  // EvalExecutionConditions
    Guard{0xc25610, 2473,
          "4923a735381a2104c8f04c8799c99a40ca1246ddeeb6a6a5a79c1a4b7587f05d"},  // ExtraContent_Init (+385 = 1)
    Guard{0xc39440, 1252,
          "967bfb21ad9057e53d1bdb23343ec37ef763cd118419fe320b32c5345c58e005"},  // ChangeSet_ExecuteAction
    Guard{0xc39b00, 2414,
          "f5b68e1498a50dabbde5b0f5dfad64cac1aae25d48a0e4102eef177dd11394da"},  // ChangeSet_BuildActions
    Guard{0xc3aa70, 362,
          "79f12f0351857bdbba94698c01b0f1d051485f7ec22e6f8a71b9b271dd7bbf13"},  // ChangeSet_BuildRpfActions
    Guard{0xc2f4d0, 195,
          "534454c356d00e897c56a4ab9a54c40bbf163a8cb234b2c640aea13fda9c5f0b"},  // ChangeSet_RevertActions
    Guard{0xc2e0b0, 186, "f68af91ce272182bd97e55bc9ce2785c0952eec10248e317e96ba645d2995eb3"},  // ChangeSet_ApplyActions
    Guard{0xc39110, 160, "601c83bc6771ded448402f8c1af74aa54358503d74412812f4b805f7425c08df"},  // DataFile_MountRpf
    Guard{0xc391b0, 202, "29847a999a329792869d0a3381fa2b3d5005c2b1e57c01f0cc1516d99b2618b8"},  // DataFile_UnmountRpf
    Guard{0xce3bb0, 483,
          "302a206d2a1422bd4d997a645ba91607ad12f5733e205f472dbfc094779b6f69"},  // InvalidateArchiveHandles
    Guard{0xce3320, 1335, "5f2c7491514111788415fd53ec07c1c3e8a076c11441fbb8e6501962caf76c05"},  // RegisterArchiveEntry
    Guard{0xcedb50, 1036,
          "f757343f9309900a56f5c85004a171c6465c7785ce23797bf730382b737c9f77"},  // ModifyArchiveHierarchy
    Guard{0x9356a0, 237,
          "3431f587144b8233aadec8e2da23b6676585413b9a2007d899d6f5e7e40f62ab"},  // MapData ModifyHierarchyStatus
    Guard{0x935790, 544,
          "b5544eb8c528f4af865ee6db8f30cd4fb2140996a902746be365d6409102de81"},  // MapData SetHierarchyRecursive
    Guard{0x935240, 585, "99c911ea064938535958a6968e124fdb0249e2a9754a876802792efa5ea51e0a"},  // SnapshotRequested
    Guard{0x935490, 517, "1087776f363ee64bedef086394fa144e54940c2f331003551d724eabc9967c00"},  // RestoreRequested
    Guard{0xc2df90, 184,
          "c2c2adf19c8300eb2e4d04dccddfd1aae98193a9fb660d8ce0526088353c8e31"},  // InteriorProxy_DisableByMapSlot
    Guard{0xc2e050, 36,
          "64d71a1758bd9b0befd37e222439cec1de937c2fbf2ac6ab9aab8131c10baa6c"},  // InteriorProxy_IsDisabledByMapSlot
    Guard{0xc2e780, 2311,
          "f024b39eea70a2d7f6f319fd278097e521e86a031964d0fbe9adaec716327344"},  // InteriorProxy_CreateStaticBounds
    Guard{0x935a30, 901, "499ea30302be67cce5652f0f039fe012f85058089250daa5044086d821bea7cb"},   // Fixup (blocking)
    Guard{0x926ee0, 465, "6b58447ed56dbeb20674a33e0c66cf0bad3d06ceeb30a16b355a3f274536640d"},   // RenderThread_Flush
    Guard{0xc2f300, 462, "3db7deae321068c4c8cf564357c671a3b36cca7d187eb4e67e0d3f62a076f52f"},   // Warp_Request
    Guard{0x127a3a0, 117, "ec7a461fadc5fce99b8dc8014e23b7d69aafdb87357d5dc4314fd345c790404c"},  // wait worker idle
    Guard{0xceecd0, 47, "583e2554ea0b1b3e7ac9b1f4633c1ea0ad19044291369f780553e42d764570da"},    // wait streaming idle
    Guard{
        0x18186e0, 768,
        "c8542434a43cb2aec3f1b45bf22d4e7df327feaa467f3b25b4b9d6e379924592"},  // BusySpinner_Update (slot order, state 0x47C7048)
    Guard{
        0xce5e50, 35,
        "71b2d5b94e307a57d977e71e67becd584c61cebaaa85d079b37dbe9c7ba0e732"},  // streaming keep-alive (skipped with the screen)
    Guard{0x52eee0, 2212,
          "cf1b3c61aa964410f3bdb028d55821efdca34264af1b44bac283749ddd72f9b9"},  // LoadingScreens_Init (context 10)
    Guard{0x530380, 616,
          "627285135fedccc88287c1e70a40832e5cd0dfbc88d6ffdf9f2eb2b66978294f"},  // LoadingScreens_Shutdown
    Guard{0xc282d0, 17,
          "aa02fc0e1932c14379106795f081495909ebc3d9789b83fbb74b42f4e3e0e658"},  // IsChangeSetLoadingScreenActive
    Guard{
        0x7c75e0, 636,
        "309cb2676436324129ff9145366686d71f2a1b7b88ca0a4184f82f0a77ace93d"},  // Replay_PlaybackUpdate (state 0x3E31ACC)
    Guard{0x676210, 425,
          "a2a5904117ae1d4953daf2cc358e5a1844bf1961b2be0cd901793738fdd2c935"}};  // editor clip load (flag 0x3E03A67)
// Obfuscated 5-byte jump stubs of the manager update (never called; only their shape is checked).
constexpr std::array stubs{std::size_t{0xc26640}, std::size_t{0xc26610}};
constexpr std::size_t manager_global = 0x29cafc8, pending_requests = 0x42fa00c, warp_state = 0x42e8740,
                      replay_state = 0x3e31acc, editor_loading = 0x3e03a67, spinner_state = 0x47c7048;
constexpr unsigned spinner_source = 3, spinner_icon = 5;
// ---- shared hook state -----------------------------------------------------------------------------------------
struct Shared {
    std::mutex mutex;
    std::uint8_t* image = nullptr;
    std::set<std::uint32_t> disabled;            // name hashes of qualifying packs that are off
    std::map<std::uint32_t, std::string> names;  // pack name per hash, for the log
    Trace trace;
    bool armed = false;
    std::string unavailable = "not armed";
    std::weak_ptr<std::function<void()>> frame;  // the running switch step (pre-hook)
};
Shared& shared() {
    static Shared value;
    return value;
}
thread_local unsigned own_depth = 0;
std::atomic<unsigned> suppressed_screens{0};
using ExecuteTracked = void (*)(void*, std::uint8_t*, std::uint32_t*, std::uint32_t*, std::uintptr_t);
using RevertTracked = void (*)(void*, std::uint8_t*, std::uint32_t*, std::uint32_t*, std::intptr_t, std::uintptr_t);
using ExecuteSet = void (*)(std::uint8_t*, std::uint32_t*, std::uint32_t*);
using BeginScreen = void (*)(void*, std::uintptr_t);
using Update = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t);
ExecuteTracked tracked_original = nullptr;
ExecuteSet set_original = nullptr;
BeginScreen screen_original = nullptr;
Update update_original = nullptr;
void note_skip(const std::uint8_t* pack, std::uint32_t set, std::string_view where) noexcept {
    try {
        auto& s = shared();
        std::lock_guard lock(s.mutex);
        auto hash = *reinterpret_cast<const std::uint32_t*>(pack + 128);
        auto name = s.names.contains(hash) ? s.names[hash] : std::format("{:#010x}", hash);
        s.trace("SL422 LIVE CHANGESET pack={} set={:#010x} kept off ({}): the mod is disabled", name, set, where);
    } catch (...) {}
}
void tracked_hook(void* manager, std::uint8_t* pack, std::uint32_t* group, std::uint32_t* set, std::uintptr_t flags) {
    if (!allow_execute_tracked(pack, group)) {
        note_skip(pack, set ? *set : 0, "session init or map group");
        return;
    }
    tracked_original(manager, pack, group, set, flags);
}
void set_hook(std::uint8_t* pack, std::uint32_t* group, std::uint32_t* set) {
    if (!allow_execute_tracked(pack, group)) {
        note_skip(pack, set ? *set : 0, "replay playback");
        return;
    }
    set_original(pack, group, set);
}
void screen_hook(void* manager, std::uintptr_t context) {
    if (!allow_loading_screen()) return;
    screen_original(manager, context);
}
std::uint64_t update_hook(std::uint64_t a, std::uint64_t b, std::uint64_t c) {
    // The switch catches its own failures; nothing may unwind into the game.
    try {
        run_frame();
    } catch (...) {}
    return update_original(a, b, c);
}
}  // namespace
// ---- hook predicates ---------------------------------------------------------------------------------------------
OwnCall::OwnCall() { ++own_depth; }
OwnCall::~OwnCall() { --own_depth; }
bool OwnCall::active() { return own_depth > 0; }
unsigned OwnCall::suppressed() { return suppressed_screens.load(); }
bool skip(std::uint32_t hash, std::uint32_t group) {
    if (OwnCall::active() || group != group_map_sp) return false;
    auto& s = shared();
    std::lock_guard lock(s.mutex);
    return s.disabled.contains(hash);
}
bool allow_execute_tracked(const std::uint8_t* pack, const std::uint32_t* group) {
    if (!pack || !group) return true;
    return !skip(*reinterpret_cast<const std::uint32_t*>(pack + 128), *group);
}
bool allow_loading_screen() {
    if (!OwnCall::active()) return true;
    ++suppressed_screens;
    return false;
}
void set_enabled(std::uint32_t hash, bool value) {
    auto& s = shared();
    std::lock_guard lock(s.mutex);
    if (value)
        s.disabled.erase(hash);
    else
        s.disabled.insert(hash);
}
bool enabled(std::uint32_t hash) {
    auto& s = shared();
    std::lock_guard lock(s.mutex);
    return !s.disabled.contains(hash);
}
bool armed() {
    auto& s = shared();
    std::lock_guard lock(s.mutex);
    return s.armed;
}
std::string unavailable() {
    auto& s = shared();
    std::lock_guard lock(s.mutex);
    return s.unavailable;
}
void run_frame() {
    std::shared_ptr<std::function<void()>> step;
    {
        auto& s = shared();
        std::lock_guard lock(s.mutex);
        step = s.frame.lock();
    }
    if (step) (*step)();
}

std::string unsupported(std::uint8_t* image) {
    if (!image) return "no verified game image";
    for (const auto& guard : guards)
        if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
            return std::format("function RVA {:x} differs", guard.rva);
    for (auto stub : stubs)
        if (image[stub] != 0xe9) return std::format("manager update stub {:x} differs", stub);
    if (auto reason = native_interiors::unsupported(image); !reason.empty()) return "interiors: " + reason;
    return {};
}
bool arm(const fs::path& executable, const Discovery& discovery, const Trace& trace) noexcept {
    auto& s = shared();
    try {
        std::lock_guard lock(s.mutex);
        if (s.armed) return true;
        s.trace = trace;
        std::vector<const LiveChangeSetPackage*> packages;
        for (const auto& p : discovery.live_change_sets)
            if (p.refusal.empty()) packages.push_back(&p);
        if (packages.empty()) {
            s.unavailable = "no live DLC map packs";
            return false;
        }
        auto image = native_ui::supported_image(executable);
        if (!image) throw std::runtime_error("the executable is not the supported build");
        if (auto reason = unsupported(image); !reason.empty()) throw std::runtime_error(reason);
        struct Site {
            std::size_t rva, size;
            const char* sha;
            void* hook;
            void** original;
        };
        std::array<Site, 4> sites{Site{0xc272a0, 516, guards[1].sha, reinterpret_cast<void*>(&tracked_hook),
                                       reinterpret_cast<void**>(&tracked_original)},
                                  Site{0xc27740, 1849, guards[2].sha, reinterpret_cast<void*>(&set_hook),
                                       reinterpret_cast<void**>(&set_original)},
                                  Site{0xc276b0, 129, guards[3].sha, reinterpret_cast<void*>(&screen_hook),
                                       reinterpret_cast<void**>(&screen_original)},
                                  Site{0x4d9aa0, 1285, guards[0].sha, reinterpret_cast<void*>(&update_hook),
                                       reinterpret_cast<void**>(&update_original)}};
        std::array<Bytes, 4> originals;
        for (std::size_t i = 0; i < sites.size(); ++i) {
            originals[i].resize(sites[i].size);
            std::memcpy(originals[i].data(), image + sites[i].rva, sites[i].size);
        }
        auto mh = MH_Initialize();
        if (mh != MH_OK && mh != MH_ERROR_ALREADY_INITIALIZED) throw std::runtime_error("hook initialization failed");
        std::size_t created = 0;
        try {
            for (; created < sites.size(); ++created)
                if (MH_CreateHook(image + sites[created].rva, sites[created].hook, sites[created].original) != MH_OK)
                    throw std::runtime_error(std::format("hook {:x} unavailable", sites[created].rva));
            for (const auto& site : sites)
                if (MH_QueueEnableHook(image + site.rva) != MH_OK) throw std::runtime_error("hook queue failed");
            if (MH_ApplyQueued() != MH_OK) throw std::runtime_error("hooks could not be enabled");
        } catch (...) {
            for (const auto& site : sites) MH_DisableHook(image + site.rva);
            while (created) MH_RemoveHook(image + sites[--created].rva);
            throw;
        }
        // Keeps function_matches (this table, NativeMapData's 0x4D9AA0/0xC27740) accepting the hooked prologues.
        for (std::size_t i = 0; i < sites.size(); ++i)
            native_ui::remember_hook(image + sites[i].rva, originals[i], sites[i].sha, sites[i].hook);
        s.image = image;
        for (const auto* p : packages) {
            s.names[p->name_hash] = p->pack;
            auto mod = std::find_if(discovery.packages.begin(), discovery.packages.end(),
                                    [&](const ModPackage& m) { return m.id == p->mod_id; });
            if (mod == discovery.packages.end() || !mod->enabled) s.disabled.insert(p->name_hash);
        }
        s.armed = true;
        s.unavailable.clear();
        trace("SL420 LIVE CHANGESET guards matched; hooks armed for {} DLC map packs ({} disabled, kept mounted and "
              "off; {} proxies reserved)",
              packages.size(), s.disabled.size(), live_change_sets::reserved_proxies(discovery));
        return true;
    } catch (const std::exception& e) {
        s.unavailable = e.what();
        trace("WARN SL497 LIVE CHANGESET switching disabled; DLC map packs keep today's rules (disabled ones are not "
              "mounted): {}",
              e.what());
        return false;
    }
}

// ---- texts and the area rule ---------------------------------------------------------------------------------------
std::string spinner_text(std::string_view text) {
    if (text.size() <= 63) return std::string(text);
    constexpr std::string_view ellipsis = "\xe2\x80\xa6";
    auto cut = 63 - ellipsis.size();
    while (cut && (static_cast<unsigned char>(text[cut]) & 0xc0) == 0x80) --cut;
    return std::string(text.substr(0, cut)) + std::string(ellipsis);
}

// ---- game view ---------------------------------------------------------------------------------------------------
NativeChangeSets::NativeChangeSets(std::uint8_t* image) : image_(image) {}
std::uint8_t* NativeChangeSets::manager() const {
    auto manager = *reinterpret_cast<std::uint8_t**>(image_ + manager_global);
    if (!manager) throw std::runtime_error("the extra-content manager is not created");
    if (manager[385] != 1) throw std::runtime_error("the extra-content manager is not initialized");
    return manager;
}
std::uint8_t* NativeChangeSets::pack(std::uint32_t hash) const {
    auto manager = this->manager();
    auto list = *reinterpret_cast<std::uint8_t**>(manager + 40);
    auto count = *reinterpret_cast<std::uint16_t*>(manager + 48);
    if (!list || count > 4096) return nullptr;
    for (unsigned i = 0; i < count; ++i)
        if (*reinterpret_cast<std::uint32_t*>(list + 288ull * i + 128) == hash) return list + 288ull * i;
    return nullptr;
}
std::vector<std::uint32_t> NativeChangeSets::group_sets(const std::uint8_t* pack, std::uint32_t group) const {
    auto groups = *reinterpret_cast<const std::uint8_t* const*>(pack + 152);
    auto count = *reinterpret_cast<const std::uint16_t*>(pack + 160);
    if (!groups || count > 256) return {};
    for (unsigned i = 0; i < count; ++i) {
        auto record = groups + 24ull * i;
        if (*reinterpret_cast<const std::uint32_t*>(record) != group) continue;
        auto sets = *reinterpret_cast<const std::uint32_t* const*>(record + 8);
        auto n = *reinterpret_cast<const std::uint16_t*>(record + 16);
        if (!sets || n > 256) throw std::runtime_error("the pack's change-set group is invalid");
        return {sets, sets + n};
    }
    return {};
}
bool NativeChangeSets::applied(const std::uint8_t* pack, std::uint32_t group, std::uint32_t set) const {
    auto list = *reinterpret_cast<const std::uint32_t* const*>(pack + 264);
    auto count = *reinterpret_cast<const std::uint16_t*>(pack + 272);
    if (!count) return false;
    if (!list || count > 4096) throw std::runtime_error("the pack's applied change-set list is invalid");
    for (unsigned i = 0; i < count; ++i)
        if (list[2 * i] == group && list[2 * i + 1] == set) return true;
    return false;
}
void NativeChangeSets::execute(std::uint8_t* pack, std::uint32_t set) const {
    auto manager = this->manager();
    std::uint32_t group = group_map_sp;
    OwnCall own;
    reinterpret_cast<ExecuteTracked>(image_ + 0xc272a0)(manager, pack, &group, &set, 7);
}
void NativeChangeSets::revert(std::uint8_t* pack, std::uint32_t set) const {
    auto manager = this->manager();
    std::uint32_t group = group_map_sp;
    OwnCall own;
    reinterpret_cast<RevertTracked>(image_ + 0xc274b0)(manager, pack, &group, &set, -1, 3);
}
std::string NativeChangeSets::busy() const {
    if (manifest_suppression_active()) return "SandLoader is rebinding an archive";
    if (reinterpret_cast<bool (*)()>(image_ + 0x530640)()) return "a loading screen is showing";
    if (*reinterpret_cast<std::uint32_t*>(image_ + warp_state)) return "a player warp is running";
    if (auto replay = *reinterpret_cast<std::int32_t*>(image_ + replay_state))
        return std::format("the Rockstar Editor is active (state {})", replay);
    if (image_[editor_loading]) return "the Rockstar Editor is loading a clip";
    if (!reinterpret_cast<bool (*)()>(image_ + 0x160d10)())
        return "the screen is faded (a cutscene, mission or script transition is running)";
    return {};
}
bool NativeChangeSets::streaming_idle() const {
    return *reinterpret_cast<std::int32_t*>(image_ + pending_requests) <= 0;
}
void NativeChangeSets::spinner_on(const std::string& text) const {
    auto value = spinner_text(text);
    reinterpret_cast<void (*)(const char*, int, unsigned)>(image_ + 0x1818e80)(value.c_str(), spinner_icon,
                                                                               spinner_source);
}
void NativeChangeSets::spinner_off() const { reinterpret_cast<void (*)(unsigned)>(image_ + 0x18186a0)(spinner_source); }
bool NativeChangeSets::spinner_shown() const {
    return reinterpret_cast<std::uint8_t (*)()>(image_ + 0x1818f50)() &&
           *reinterpret_cast<std::int32_t*>(image_ + spinner_state) == 4;
}
void NativeChangeSets::finish() const { reinterpret_cast<void (*)(int)>(image_ + 0x783a80)(0); }

// ---- switch logic --------------------------------------------------------------------------------------------------
void ChangeSetSwitch::show(const std::string& verb) {
    spinner_on(verb + " " + label + "\xe2\x80\xa6");
    spinner = true;
}
void ChangeSetSwitch::hide() {
    if (spinner) spinner_off();
    spinner = false;
}
void ChangeSetSwitch::fail(std::string why) {
    failed = true;
    error = std::move(why);
    log("ERROR SL499 LIVE CHANGESET switch failed: " + error);
    if (!touched) {
        hide();
        phase = Phase::restored;
        return;
    }
    show("Restoring");
    phase = Phase::restoring;
    next = changed.size();
}
void ChangeSetSwitch::frame() {
    try {
        if (rollback_requested && !failed && phase != Phase::restoring && phase != Phase::restored) {
            failed = true;
            if (!touched) {
                hide();
                phase = Phase::restored;
                log("SL426 LIVE CHANGESET switch withdrawn before anything changed");
                return;
            }
            show("Restoring");
            phase = Phase::restoring;
            next = changed.size();
        }
        switch (phase) {
        case Phase::idle:
            deadline = now() + pending_timeout;
            phase = Phase::waiting;
            log(std::format("SL423 LIVE CHANGESET switch {} requested for {} change sets", on ? "on" : "off",
                            sets.size()));
            [[fallthrough]];
        case Phase::waiting:
            waiting = blocker();
            if (!waiting.empty()) {
                if (now() > deadline)
                    fail("live DLC map switch timed out: " + waiting +
                         "; nothing was changed. Select the mod again once the game is idle");
                return;
            }
            show(on ? "Applying" : "Removing");
            since = now();
            phase = Phase::lead;
            log("SL428 LIVE CHANGESET busy spinner on");
            return;
        case Phase::lead:
            if (now() - since < lead_max && (now() - since < lead_min || !spinner_shown())) return;
            // Checked again right before anything is touched: the game state may have changed meanwhile.
            waiting = blocker();
            if (!waiting.empty()) {
                hide();
                phase = Phase::waiting;
                log("SL423 LIVE CHANGESET waiting again: " + waiting);
                return;
            }
            phase = Phase::sets;
            next = 0;
            [[fallthrough]];
        case Phase::sets: {
            while (next < sets.size() && applied(sets[next].hash) == on) ++next;
            if (next == sets.size()) {
                if (auto problem = verify(on); !problem.empty()) {
                    fail("the pack is not " + std::string(on ? "on" : "off") +
                         " after its change sets ran: " + problem);
                    return;
                }
                publish(on);
                finish();
                log(std::format("SL425 LIVE CHANGESET switched {} ({} change sets); waiting for streaming to settle",
                                on ? "on" : "off", changed.size()));
                phase = Phase::settle;
                since = now();
                return;
            }
            // One change set per frame: each blocks the main thread while the game tears down and rebuilds the area.
            const auto& set = sets[next];
            touched = true;
            auto started = now();
            (on ? execute : revert)(set.hash);
            changed.push_back(set.hash);
            log(std::format("SL424 LIVE CHANGESET {} {} in {} ms", on ? "applied" : "reverted", set.name,
                            now() - started));
            if (applied(set.hash) != on) {
                fail("change set " + set.name + " did not " + (on ? "apply" : "revert"));
                return;
            }
            ++next;
            return;
        }
        case Phase::settle:
            if (now() - since < settle_timeout && (now() - since < settle_min || !settled())) return;
            if (!settled())
                log("WARN SL498 LIVE CHANGESET streaming still busy after the switch; the spinner is hidden anyway");
            hide();
            phase = Phase::done;
            log("SL425 LIVE CHANGESET streaming settled; busy spinner off");
            return;
        case Phase::restoring: {
            // Back to the previous state, last changed set first, one per frame.
            while (next && applied(changed[next - 1]) != on) --next;
            if (!next) {
                auto problem = verify(!on);
                publish(!on);
                finish();
                hide();
                phase = Phase::restored;
                log(problem.empty() ? std::string("SL426 LIVE CHANGESET previous state restored")
                                    : "ERROR SL499 LIVE CHANGESET previous state only partly restored: " + problem);
                return;
            }
            auto hash = changed[--next];
            touched = true;
            (on ? revert : execute)(hash);
            log(std::format("SL426 LIVE CHANGESET restored change set {:#010x}", hash));
            if (applied(hash) == on) {
                hide();
                phase = Phase::restored;
                log(std::format(
                    "ERROR SL499 LIVE CHANGESET change set {:#010x} could not be restored; restart the game", hash));
            }
            return;
        }
        case Phase::done:
        case Phase::restored: return;
        }
    } catch (const std::exception& e) {
        if (phase == Phase::restoring) {
            hide();
            phase = Phase::restored;
            log(std::string("ERROR SL499 LIVE CHANGESET restore failed: ") + e.what());
        } else
            fail(e.what());
    }
}

// ---- transaction ---------------------------------------------------------------------------------------------------
struct NativeChangeSetTransaction::Impl {
    std::uint8_t* image;
    LiveChangeSetPackage package;
    NativeChangeSets game;
    native_interiors::NativeInteriors interiors;
    Trace trace;
    mutable std::mutex mutex;
    ChangeSetSwitch change;
    std::shared_ptr<std::function<void()>> step;
    Impl(std::uint8_t* base, const LiveChangeSetPackage& p, const std::string& label, bool enable, const Trace& sink)
        : image(base), package(p), game(base), interiors(base), trace(sink) {
        auto restart = [&](const std::string& why) {
            return std::runtime_error("Restart required: " + package.archive + ": " + why);
        };
        auto record = game.pack(package.name_hash);
        if (!record) throw restart("the game did not mount the DLC pack " + package.pack);
        auto sets = game.group_sets(record, group_map_sp);
        std::vector<std::uint32_t> expected;
        for (const auto& set : package.sets) expected.push_back(set.hash);
        if (sets != expected)
            throw restart(
                std::format("the game holds {} GROUP_MAP_SP change sets for the pack, its setup2.xml lists {}",
                            sets.size(), expected.size()));
        unsigned on = 0;
        for (auto set : sets) on += game.applied(record, group_map_sp, set);
        if (on && on != sets.size())
            throw restart(std::format("the pack is only partly applied ({} of {} change sets)", on, sets.size()));
        if (enable && !on) {
            auto pool = interiors.pool();
            std::size_t missing = 0;
            for (const auto& map : package.maps)
                if (map.interior) {
                    auto slot = interiors.slot(map.name);
                    if (!slot || !interiors.proxy(*slot)) ++missing;
                }
            trace("SL423 LIVE CHANGESET proxy pool capacity={} used={} new_interiors={}", pool.capacity, pool.used,
                  missing);
            if (pool.used + missing > pool.capacity)
                throw restart(std::format("the interior proxy pool is full ({}/{})", pool.used, pool.capacity));
        }
        if (!enable && on)
            if (auto problem = overlay_state(true); !problem.empty()) throw restart(problem);
        for (const auto& set : package.sets) change.sets.push_back({set.hash, set.name});
        change.on = enable;
        change.label = label;
        change.blocker = [this] {
            // No player-position rule: the user wants switches forced wherever the player is (the game itself
            // relocates a player standing in a reverted interior). Only game-state conflicts wait.
            if (auto reason = busy(); !reason.empty()) return "the game is busy (" + reason + ")";
            return std::string{};
        };
        change.applied = [this](std::uint32_t set) { return game.applied(pack(), group_map_sp, set); };
        change.execute = [this](std::uint32_t set) { game.execute(pack(), set); };
        change.revert = [this](std::uint32_t set) { game.revert(pack(), set); };
        change.verify = [this](bool value) { return verify(value); };
        change.spinner_on = [this](const std::string& text) { game.spinner_on(text); };
        change.spinner_off = [this] { game.spinner_off(); };
        change.spinner_shown = [this] { return game.spinner_shown(); };
        change.settled = [this] { return game.streaming_idle() && busy().empty(); };
        auto hash = package.name_hash;
        change.publish = [hash](bool value) { set_enabled(hash, value); };
        change.finish = [this] { game.finish(); };
        change.now = [] { return static_cast<std::uint64_t>(GetTickCount64()); };
        auto id = package.mod_id;
        change.log = [this, id](const std::string& line) { trace("{} mod={}", line, id); };
    }
    // Looked up on every use: the game may grow its pack array when it mounts more packs.
    std::uint8_t* pack() const {
        auto record = game.pack(package.name_hash);
        if (!record) throw std::runtime_error("the game no longer lists the DLC pack " + package.pack);
        return record;
    }
    // Map change set, island switch, deferred IPL update, content transition (NativeMapData) and the game states above.
    std::string busy() const {
        if (auto reason = interiors.maps().busy(); !reason.empty()) return reason;
        return game.busy();
    }
    // Overlay members while the pack is applied: every member of one overlay archive is served by the same native
    // archive. A member served elsewhere means another archive stacked on top of the pack (its revert would hand
    // the name back to a closed archive). Nothing is required once reverted.
    std::string overlay_state(bool applied) const {
        if (!applied) return {};
        for (const auto& archive : package.overlay_archives) {
            std::uint32_t owner = 0;
            for (std::size_t i = 0; i < package.files.size(); ++i) {
                if (package.file_archives[i] != archive) continue;
                auto binding = interiors.streaming().file(package.files[i]);
                if (!binding.supported) continue;
                if (binding.index == UINT32_MAX) return package.files[i] + " is not registered by the game";
                auto id = interiors.archive(binding.index);
                if (!id) return package.files[i] + " has no archive registration";
                if (!owner)
                    owner = id;
                else if (owner != id)
                    return package.files[i] + " is served by another archive than the rest of " + archive +
                           " (another pack overlays it)";
            }
        }
        return {};
    }
    std::string verify(bool on) const {
        for (const auto& set : package.sets)
            if (game.applied(pack(), group_map_sp, set.hash) != on)
                return set.name + (on ? " is not applied" : " is still applied");
        if (auto problem = overlay_state(on); !problem.empty()) return problem;
        // Observed, not required (a map the mod itself serves script-managed stays hidden while on).
        for (const auto& map : package.maps) {
            if (map.overlay) continue;
            auto slot = interiors.slot(map.name);
            std::string note;
            if (!slot) {
                if (on) note = map.name + ".ymap is not registered";
            } else if (interiors.maps().ignored(*slot) == on)
                note = map.name + (on ? ".ymap is hidden" : ".ymap is still streamable");
            else if (map.interior)
                if (auto proxy = interiors.proxy(*slot); proxy && proxy->disabled == on)
                    note = "the interior of " + map.name + (on ? " is disabled" : " is still enabled");
            if (!note.empty())
                trace("WARN SL498 LIVE CHANGESET after switching {}: {} mod={}", on ? "on" : "off", note,
                      package.mod_id);
        }
        return {};
    }
};
NativeChangeSetTransaction::NativeChangeSetTransaction(std::uint8_t* image, const LiveChangeSetPackage& package,
                                                       const std::string& label, bool enable, const Trace& trace) {
    // Before any game state is read: without the armed hooks or with a refused package the row is restart-only.
    if (!armed())
        throw std::runtime_error("Restart required: " + package.archive +
                                 ": live DLC map switching is unavailable (SL497: " + unavailable() + ")");
    if (!package.refusal.empty())
        throw std::runtime_error("Restart required: " + package.archive + ": " + package.refusal);
    impl_ = std::make_shared<Impl>(image, package, label, enable, trace);
    std::weak_ptr<Impl> weak = impl_;
    impl_->step = std::make_shared<std::function<void()>>([weak] {
        if (auto impl = weak.lock()) {
            std::lock_guard lock(impl->mutex);
            impl->change.frame();
        }
    });
}
NativeChangeSetTransaction::~NativeChangeSetTransaction() {
    if (!impl_) return;
    {
        auto& s = shared();
        std::lock_guard lock(s.mutex);
        if (s.frame.lock() == impl_->step) s.frame.reset();
    }
    std::lock_guard lock(impl_->mutex);
    if (impl_->change.spinner) {
        try {
            impl_->game.spinner_off();
        } catch (...) {}
    }
}
bool NativeChangeSetTransaction::apply() {
    {
        auto& s = shared();
        std::lock_guard lock(s.mutex);
        s.frame = impl_->step;
    }
    std::lock_guard lock(impl_->mutex);
    const auto& change = impl_->change;
    if (change.failed) {
        if (change.restored())
            throw std::runtime_error(change.error.empty() ? "live DLC map switch failed" : change.error);
        throw std::runtime_error(change.error);
    }
    return change.applied_ok();
}
bool NativeChangeSetTransaction::rollback() {
    {
        auto& s = shared();
        std::lock_guard lock(s.mutex);
        s.frame = impl_->step;
    }
    std::lock_guard lock(impl_->mutex);
    impl_->change.request_rollback();
    return impl_->change.restored();
}
std::string NativeChangeSetTransaction::stage() const {
    std::lock_guard lock(impl_->mutex);
    const auto& change = impl_->change;
    using Phase = ChangeSetSwitch::Phase;
    switch (change.phase) {
    case Phase::idle: return "Starting... (continues once the game is not paused)";
    case Phase::waiting: {
        if (change.waiting.empty()) return "Waiting for the game...";
        auto left = change.deadline > GetTickCount64() ? (change.deadline - GetTickCount64() + 999) / 1000 : 0;
        return std::format("Waiting: {}. Gives up in {} s without changes.", change.waiting, left);
    }
    case Phase::lead:
    case Phase::sets: return change.on ? "Applying..." : "Removing...";
    case Phase::settle:
        return change.on ? "Applying... (the area is streaming in)" : "Removing... (the area is streaming in)";
    case Phase::restoring: return "Restoring previous mod state...";
    default: return {};
    }
}
}  // namespace sandloader::native_change_sets
