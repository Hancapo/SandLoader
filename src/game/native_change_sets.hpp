#pragma once
#include "native_interiors.hpp"
#include "sandloader/live_change_sets.hpp"
#include <functional>
#include <memory>
#include <optional>

// Live on/off of DLC map change-set packs on the game side (docs/live-dlc-maps.md). The pack stays mounted; SandLoader applies or reverts its
// GROUP_MAP_SP change sets one per frame with the game's own tracked per-set functions (ExecuteChangeSetTracked
// 0xC272A0 flags 7, RevertChangeSetTracked 0xC274B0 mask -1 flags 3) from a pre-hook of the per-frame map update
// 0x4D9AA0, shows the game's busy spinner (0x1818E80 source 3) instead of the change sets' full-screen loading
// screen (BeginChangeSetLoadingScreen 0xC276B0 is skipped for SandLoader's calls only) and keeps disabled packs off
// at session init and replay playback (pre-hooks of 0xC272A0 and ExecuteChangeSet 0xC27740).
namespace sandloader::native_change_sets {
// Every function, global and hook site the change-set engine reads, calls or hooks; empty when all match.
std::string unsupported(std::uint8_t* verified_image);
// Called once by the startup worker before patches are built: checks the guards and installs the four hooks.
// False (with WARN SL497) keeps today's semantics: disabled change-set packs are not mounted, rows restart-only.
bool arm(const fs::path& executable, const Discovery&, const Trace&) noexcept;
bool armed();
std::string unavailable();
// The state the session-init / replay hooks keep: a disabled pack's GROUP_MAP_SP is never applied by the game.
void set_enabled(std::uint32_t pack_name_hash, bool enabled);
bool enabled(std::uint32_t pack_name_hash);
// Whether a game call applying group for the pack is skipped (pack disabled, group GROUP_MAP_SP, not SandLoader's).
bool skip(std::uint32_t pack_name_hash, std::uint32_t group);
// SandLoader's own change-set call on this thread: bypasses skip() and suppresses the change set's loading screen.
class OwnCall {
public:
    OwnCall();
    ~OwnCall();
    OwnCall(const OwnCall&) = delete;
    static bool active();
    // Loading-screen requests skipped inside OwnCall scopes since start (BeginChangeSetLoadingScreen pre-hook).
    static unsigned suppressed();
};
// Hook bodies, exposed for tests (the armed hooks forward to the trampolines when these return true).
bool allow_execute_tracked(const std::uint8_t* pack, const std::uint32_t* group);
bool allow_loading_screen();

// Busy spinner text: at most 63 bytes, cut at a UTF-8 boundary ("…" appended when cut).
std::string spinner_text(std::string_view text);

// Game-thread view of the extra-content manager and the pack records (mgr = *(image+0x29CAFC8)).
class NativeChangeSets {
    std::uint8_t* image_;

public:
    explicit NativeChangeSets(std::uint8_t* verified_image);
    std::uint8_t* manager() const;
    std::uint8_t* pack(std::uint32_t name_hash) const;  // 288-byte record, +128 == hash
    std::vector<std::uint32_t> group_sets(const std::uint8_t* pack, std::uint32_t group) const;  // +152/+160
    bool applied(const std::uint8_t* pack, std::uint32_t group, std::uint32_t set) const;        // +264/+272
    void execute(std::uint8_t* pack, std::uint32_t set) const;  // GROUP_MAP_SP, inside OwnCall
    void revert(std::uint8_t* pack, std::uint32_t set) const;
    std::string busy() const;     // empty when nothing blocks
    bool streaming_idle() const;  // pending requests <= 0
    void spinner_on(const std::string& text) const;
    void spinner_off() const;
    bool spinner_shown() const;
    void finish() const;  // Replay_ResetRecordState(0)
};

// The live on/off of one pack, one step per frame on the game thread; operations injected so tests drive it.
struct ChangeSetSwitch {
    struct Set {
        std::uint32_t hash = 0;
        std::string name;
    };
    std::vector<Set> sets;                 // GROUP_MAP_SP order
    bool on = false;                       // target state
    std::string label;                     // mod name for the spinner
    std::function<std::string()> blocker;  // empty when the switch may start now
    std::function<bool(std::uint32_t)> applied;
    std::function<void(std::uint32_t)> execute, revert;
    std::function<std::string(bool)> verify;  // the whole pack in that state; empty when it is
    std::function<void(const std::string&)> spinner_on;
    std::function<void()> spinner_off;
    std::function<bool()> spinner_shown, settled;
    std::function<void(bool)> publish;  // session-init / replay hook state follows the game
    std::function<void()> finish;
    std::function<std::uint64_t()> now;
    std::function<void(const std::string&)> log;
    // Pending requests give up after pending_timeout without changes; the spinner shows for lead_min (at most
    // lead_max) before the first blocking call; streaming around the player settles within settle_timeout.
    static constexpr std::uint64_t pending_timeout = 60000, lead_min = 300, lead_max = 2000, settle_min = 1000,
                                   settle_timeout = 30000;
    enum class Phase { idle, waiting, lead, sets, settle, done, restoring, restored };
    Phase phase = Phase::idle;
    std::size_t next = 0;
    std::uint64_t deadline = 0, since = 0;
    bool touched = false, failed = false, rollback_requested = false, spinner = false;
    std::string waiting, error;
    std::vector<std::uint32_t> changed;  // sets this switch changed, in order
    void frame();                        // one step (pre-hook of the per-frame map update)
    void request_rollback() { rollback_requested = true; }
    bool applied_ok() const { return phase == Phase::done; }
    bool restored() const { return phase == Phase::restored; }

private:
    void fail(std::string why);
    void show(const std::string& verb);
    void hide();
};
// Builds the switch for a package against the running game and runs it from the map-update pre-hook; throws
// "Restart required: ..." when the game does not hold the pack exactly as classified.
class NativeChangeSetTransaction {
    struct Impl;
    std::shared_ptr<Impl> impl_;

public:
    NativeChangeSetTransaction(std::uint8_t* verified_image, const LiveChangeSetPackage&, const std::string& label,
                               bool enable, const Trace&);
    ~NativeChangeSetTransaction();
    bool apply();     // true once applied, verified and settled; throws when it failed (then rollback())
    bool rollback();  // true once the previous state is back
    // "Waiting: ...", "Applying <mod>..." etc. while running, else empty.
    std::string stage() const;
};
// Tests: runs the registered switch steps as the armed pre-hook does once per frame.
void run_frame();
}  // namespace sandloader::native_change_sets
