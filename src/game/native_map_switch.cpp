// MapSwitch: the multi-frame unload, retire, rebind and reload state machine of a live map switch.
#include "native_map_transaction_internal.hpp"
#include <algorithm>
#include <format>
#include <stdexcept>

namespace sandloader::native_map_transaction_detail {
// One nonblocking pass; true when every slot is unloaded.
bool MapSwitch::unload(std::string& blocker) {
    bool done = true;
    for (const auto& slot : slots) {
        auto current = state(slot.local);
        if (unloaded(current)) continue;
        auto status = current.flags & 3;
        // The box streamer drops its own required flag once the slot is ignored; never steal it.
        if (!(current.flags & owned_mask) &&
            ((status == 1 && current.references == 1) || (status > 1 && !current.references))) {
            // Removing an interior map destroys its CInteriorInst at once: never while someone uses it.
            if (auto held = hold ? hold(slot.local) : std::string{}; !held.empty()) {
                done = false;
                if (blocker.empty()) blocker = held;
                continue;
            }
            remove(slot.local);
            current = state(slot.local);
        }
        if (!unloaded(current)) {
            done = false;
            if (blocker.empty())
                blocker = std::format("map slot {} stays in use (flags={:#x} refs={})", slot.local, current.flags,
                                      current.references);
        }
    }
    return done;
}
void MapSwitch::suspend() {
    for (const auto& slot : slots) set_ignored(slot.local, true);
}
// A script may have activated a slot meanwhile (bit cleared): leave its choice in place.
void MapSwitch::restore() {
    for (const auto& slot : slots)
        if (!slot.ignored && ignored(slot.local)) set_ignored(slot.local, false);
}
// Box flag bit2 on every collision slot (the write SetGroupEnabled 0x931E90 makes): the box streamer drops its
// required flag 1 at its next update and entities stop waiting for the collision (they may fall).
void MapSwitch::hold_bounds() {
    if (bounds_held) return;
    unsigned loaded = 0, copies = 0;
    for (auto& slot : bounds) {
        slot.ignored = bound_ignored(slot.local);
        if (!bounds_seen) slot.resident = !unloaded(bound_state(slot.local));
        loaded += slot.resident;
        copies += slot.copy;
    }
    bounds_seen = true;
    for (const auto& slot : bounds) set_bound_ignored(slot.local, true);
    bounds_held = true;
    log(std::format("SL432 LIVE COLLISION ignored {} collision slots ({} loaded, {} interior copies); draining "
                    "after the next game update",
                    bounds.size(), loaded, copies));
}
// Exactly the bits SandLoader set; an owner (REQUEST_IPL of a bounds group) that cleared one meanwhile keeps its choice.
void MapSwitch::release_bounds() {
    if (!bounds_held) return;
    unsigned restored_bits = 0;
    for (const auto& slot : bounds)
        if (!slot.ignored && bound_ignored(slot.local)) {
            set_bound_ignored(slot.local, false);
            ++restored_bits;
        }
    bounds_held = false;
    log(std::format("SL434 LIVE COLLISION restored {} of {} collision ignore bits (the others were set by their owner)",
                    restored_bits, bounds.size()));
}
// One pass: interior copies first (RemoveObject refuses a source with dependants), then the archives' collisions.
bool MapSwitch::drain_collision(std::string& blocker) {
    std::vector<unsigned> copies, members;
    for (const auto& slot : bounds) (slot.copy ? copies : members).push_back(slot.local);
    auto stuck = [&](bool copy) {
        for (const auto& slot : bounds)
            if (slot.copy == copy)
                if (auto current = bound_state(slot.local); !current.unloaded()) {
                    blocker = std::format("{} {} stays in use (flags={:#x} refs={})",
                                          copy ? "interior collision copy" : "collision slot", slot.local,
                                          current.flags, current.references);
                    return false;
                }
        return true;
    };
    if (!copies.empty() && !drain_bounds(copies)) {
        stuck(true);
        return false;
    }
    if (!members.empty() && !drain_bounds(members)) {
        stuck(false);
        return false;
    }
    return true;
}
// Shared by apply and rollback: unload maps, wait for render retirement, retire members; with collisions then
// ignore them, and from the next callback on drain them (re-retiring the assets) until the archives are idle.
// The final stage re-validates on every call, so bind always runs in the callback whose drain succeeded.
bool MapSwitch::clear(unsigned& stage, std::string& blocker) {
    if (stage == 0) {
        if (!unload(blocker)) return false;
        stage = 1;
        frames = 0;
    }
    if (stage == 1) {
        std::string reloaded;
        if (!unload(reloaded)) {
            stage = 0;
            blocker = reloaded;
            return false;
        }
        // Draw lists keep deferred type/drawable refs until their buffers retire.
        if (++frames < retire_frames) return false;
        blocker = retire();
        if (!blocker.empty()) return false;
        stage = 2;
    }
    if (bounds.empty()) return true;
    // Collision stays while maps unload; it is ignored only now, and drained one game update later.
    if (stage == 2) {
        hold_bounds();
        stage = 3;
        blocker = "collision is being released";
        return false;
    }
    // A world flush, transition or IPL update in flight owns the world for a moment: wait for it to pass.
    if (blocker = busy(); !blocker.empty()) return false;
    if (!drain_collision(blocker)) return false;
    blocker = retire();
    if (!blocker.empty()) return false;
    log(std::format("SL433 LIVE COLLISION {} collision slots drained; rebinding in this callback", bounds.size()));
    return true;
}
bool MapSwitch::apply() {
    if (failed || reverting) throw std::runtime_error("map switch requires rollback");
    if (applied) return true;
    try {
        if (phase == 0) {
            if (auto reason = busy(); !reason.empty()) throw std::runtime_error("live map switch refused: " + reason);
            if (ready) {
                waiting = ready();
                if (!waiting.empty()) {
                    if (!deadline) deadline = now() + pending_timeout;
                    if (now() > deadline)
                        throw std::runtime_error("live map switch timed out: " + waiting +
                                                 "; nothing was changed. Select the mod again");
                    return false;
                }
            }
            for (auto& slot : slots) {
                slot.ignored = ignored(slot.local);
                auto current = state(slot.local);
                slot.resident = !unloaded(current);
                if (slot.resident)
                    if (auto reason = owner(slot.local); !reason.empty())
                        throw std::runtime_error(
                            std::format("live map switch refused: loaded map slot {} {}", slot.local, reason));
            }
            touched = true;
            suspend();
            log(std::format(
                "SL402 LIVE MAP suspended {} map slots ({} loaded); unloading", slots.size(),
                std::count_if(slots.begin(), slots.end(), [](const MapSlot& slot) { return slot.resident; })));
            deadline = now() + unload_timeout;
            phase = 1;
        }
        if (phase == 1) {
            std::string blocker;
            if (!clear(clear_stage, blocker)) {
                if (now() > deadline)
                    throw std::runtime_error("live map switch timed out: " + blocker +
                                             "; move away from the area and try again");
                return false;
            }
            // Mark first: bind is idempotent per archive, so rollback always restores sources.
            bound = true;
            bind(true);
            release_bounds();
            restore();
            log("SL403 LIVE MAP archives rebound to the next generation; maps streamable again");
            restored_at = now();
            deadline = restored_at + reload_timeout;
            phase = 2;
        }
        if (phase == 2) {
            auto elapsed = now() - restored_at;
            for (const auto& slot : slots) {
                if (!slot.resident) continue;
                auto current = state(slot.local);
                if ((current.flags & 3) == 1) continue;
                // Not loaded: acceptable only once the box streamer no longer selects it.
                if (elapsed >= reload_grace && unloaded(current) && !selected(slot.local) &&
                    !(current.flags & owned_mask))
                    continue;
                if (now() > deadline)
                    throw std::runtime_error(
                        std::format("live map switch timed out: map slot {} did not reload", slot.local));
                return false;
            }
            for (const auto& slot : bounds) {
                if (!slot.resident) continue;
                auto current = bound_state(slot.local);
                if ((current.flags & 3) == 1) continue;
                // The streamer re-requests a collision only while its (stock) box is selected.
                if (elapsed >= reload_grace && unloaded(current) && !bound_selected(slot.local) &&
                    !(current.flags & owned_mask))
                    continue;
                if (now() > deadline)
                    throw std::runtime_error(
                        std::format("live map switch timed out: collision slot {} did not reload", slot.local));
                return false;
            }
            applied = true;
            if (!bounds.empty())
                log("SL435 LIVE COLLISION previously loaded collisions reloaded from the next generation");
            log("SL404 LIVE MAP switch applied; previously loaded maps reloaded");
        }
        return true;
    } catch (...) {
        failed = true;
        throw;
    }
}
bool MapSwitch::rollback() {
    reverting = true;
    if (restored) return true;
    if (!touched) {
        restored = true;
        return true;
    }
    if (bound) {
        if (revert_phase == 0) {
            suspend();
            revert_phase = 1;
            frames = 0;
        }
        // A failed rebind is retried from the final stage, which drains again first.
        unsigned stage = revert_phase - 1;
        std::string blocker;
        auto done = clear(stage, blocker);
        revert_phase = stage + 1;
        if (!done) return false;
        bind(false);
        bound = false;
    }
    release_bounds();
    restore();
    restored = true;
    if (!bounds.empty()) log("SL436 LIVE COLLISION previous collisions and their ignore bits restored");
    log("SL405 LIVE MAP previous archives and streamability restored");
    return true;
}
}  // namespace sandloader::native_map_transaction_detail
