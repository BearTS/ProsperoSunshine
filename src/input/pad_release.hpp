// SPDX-License-Identifier: GPL-3.0-only
// Taking a device's controllers off the console while its stream goes on (the control socket's RELEASEPADS, the web
// page's "Release controller"), kept apart from the system calls so that the tests can run it
// (tests/pad_release_test.cpp). The platform (input_seats_ps5.cpp, release_pads; input_pads_ps5.cpp, apply_gamepad) does
// what is decided here:
// - Removing a controller is two steps, a neutral state and the removal itself (pad.h, ps_pad_remove). Only the removal
//   decides: a controller that is gone is released whatever the neutral state did, and one the console refused to remove
//   is still on it. The host keeps that one as it was, in its profile, with its handle: nothing is reported as released
//   that is still there, and the same command tries again.
// - The answer says how many went and how many didn't. Some of each is a success with a count of both.
// - A released slot waits for its client: the next press adds the controller again. If its client held something when it
//   was taken off, that press's next packet would add it again at once (a trigger held, a stick pushed over), so such a
//   slot first waits for a state with nothing held.
//   Only what the client itself sent counts for that, and for the press: Sunshine also makes states up (its timer for
//   a held Select lets Select go and presses PS, a session's end lets everything go).
// - Adding it again can fail for a moment (the console's bus right after a removal). A released slot keeps waiting then:
//   Sunshine still has the controller and would never announce it anew. It tries again at the pace of a watching slot,
//   at most once a second, until the controller is on the console again or the slot is freed, also when it is shown as
//   watching in between (its device had no profile for it at one try).
// Portable.
#pragma once
#include <chrono>
#include <string>

namespace prospero {

// What removing one controller came to, by the results of its two steps (0 is success).
enum class PadRemoval { removed, refused };

inline PadRemoval pad_removal(int neutral_rc, int removal_rc) {
    (void)neutral_rc;  // a neutral state that didn't go leaves nothing behind once the controller is gone
    return removal_rc == 0 ? PadRemoval::removed : PadRemoval::refused;
}

// One RELEASEPADS over a device's controllers.
struct ReleaseCount {
    int released = 0;  // taken off the console; their slots wait
    int refused = 0;   // the console didn't remove them: still on it, as they were
    bool operator==(const ReleaseCount &) const = default;
};

// "OK released=<n> refused=<m>" when at least one went, else "ERR ...": none was on the console, or the console removed
// none of them.
inline std::string release_answer(const ReleaseCount &count) {
    if (count.released <= 0 && count.refused <= 0) return "ERR no controller of that device is on the console";
    if (count.released <= 0)
        return "ERR the console didn't remove " + std::to_string(count.refused) + " controller(s) of that device; still on it, try again";
    return "OK released=" + std::to_string(count.released) + " refused=" + std::to_string(count.refused > 0 ? count.refused : 0);
}

/// A slot that waits for its client to use its controller (again).
class ReleaseGate {
public:
    // Its controller was taken off; `held`: its client's last state had something pressed or pushed.
    void release(bool held) {
        wait_for_neutral_ = held;
        retries_ = true;
    }
    // The slot starts anew (a new controller, or the old one is back on the console).
    void clear() { wait_for_neutral_ = retries_ = false; }
    // A state for the slot's controller, `used` when something is pressed or pushed in it; `real` when it is what its
    // client sent (a packet being passed on), not a state Sunshine made up itself. Whether that adds the controller again.
    bool admits(bool used, bool real) {
        // Only what the client sent counts, for letting go and for pressing. Sunshine's timer for a held Select lets
        // Select go and presses PS itself (input.cpp): taken for the client's, that pair was "nothing held, then a new
        // press" and put the controller back while Select was still down. A session's reset is no letting go either.
        if (!real) return false;
        if (wait_for_neutral_) {
            if (!used) wait_for_neutral_ = false;
            return false;
        }
        return used;
    }
    // Its device has no profile for it now: it watches. It still retries: Sunshine keeps the controller it had, and the
    // slot only starts anew once it is on the console again or freed (clear).
    void watches() {}
    bool waits_for_neutral() const { return wait_for_neutral_; }
    // Whether the slot goes on trying after adding its controller failed.
    bool retries() const { return retries_; }

private:
    bool wait_for_neutral_ = false;
    bool retries_ = false;
};

// A waiting slot as the platform keeps it: references into its per-slot arrays, so that what is decided here is what the
// host does (input_pads_ps5.cpp, apply_gamepad; input_seats_ps5.cpp, release_pads).
struct WaitingSlot {
    using clock = std::chrono::steady_clock;
    bool &waiting;    // no controller on the console; a press of its client adds one
    bool &watching;   // it tries at most once every retry_gap: its device had no profile for it, or it was released
    bool &released;   // shown as released: taken off from the web page and not tried since
    ReleaseGate &gate;
    clock::time_point &tried;  // its last try
};

// How often a slot that watches, or one that was released, tries to add its controller while its client presses.
constexpr std::chrono::seconds retry_gap{1};

// The controller was taken off the console (RELEASEPADS); `held` as for ReleaseGate::release.
inline void pad_released(WaitingSlot slot, bool held) {
    slot.waiting = slot.watching = slot.released = true;
    slot.gate.release(held);
    slot.tried = {};
}

// Its controller was lost on the console: a profile switch failed, and so did the way back to its profile
// (input_seats_ps5.cpp, switch_seat). The slot waits as a released one does, so that a press after letting go adds it
// again and a failure keeps it trying; `held` as for pad_released, and the player is holding the switch then. Shown as
// watching, not as released: nobody took it off from the web page. Before, the slot ended with no controller and not
// waiting, and nothing brought the controller back for the rest of the stream.
inline void pad_lost(WaitingSlot slot, bool held) {
    pad_released(slot, held);
    slot.released = false;
}

// Whether the slot tries to add its controller for this state, at `now`.
inline bool tries_open(WaitingSlot slot, bool used, bool real, WaitingSlot::clock::time_point now) {
    if (!slot.waiting || !slot.gate.admits(used, real)) return false;
    if ((slot.watching || slot.gate.retries()) && now - slot.tried < retry_gap) return false;
    slot.tried = now;
    return true;
}

// What became of the try.
inline void pad_opened(WaitingSlot slot) {
    slot.waiting = slot.watching = slot.released = false;
    slot.gate.clear();
}

// Its device has no profile for it: it watches like any other, and is shown so.
inline void pad_watches(WaitingSlot slot) {
    slot.watching = true;
    slot.released = false;
    slot.gate.watches();
}

// Adding it failed. A slot that was released keeps waiting (see above), also when it was told in between that its device
// has no profile for it and is shown as watching: going by `released`, which that takes away, it gave up at the first
// failure after it and no press tried again. Any other gives up, as before: its client's controller was never on the
// console.
inline void pad_open_failed(WaitingSlot slot) {
    if (!slot.gate.retries()) slot.waiting = slot.watching = false;
}

}  // namespace prospero
