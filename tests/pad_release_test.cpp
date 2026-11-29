// SPDX-License-Identifier: GPL-3.0-only
// The functions under test are the ones the platform calls (input_pads_ps5.cpp, apply_gamepad; input_seats_ps5.cpp,
// release_pads): the slot's flags live here as they live in its arrays, and time is a number the test moves.
#include "input/pad_release.hpp"
#include <cassert>
#include <cerrno>
using namespace prospero;
using namespace std::chrono_literals;

namespace {
// One slot's flags, as input_raw_t keeps them per slot, and the clock.
struct Flags {
    bool waiting = false, watching = false, released = false;
    ReleaseGate gate;
    WaitingSlot::clock::time_point tried{};
    WaitingSlot::clock::time_point now = WaitingSlot::clock::time_point() + 1h;
    WaitingSlot slot() { return {waiting, watching, released, gate, tried}; }
    // A state of its controller arrives: whether the platform would try to add it now.
    bool state(bool used, bool real = true) { return tries_open(slot(), used, real, now); }
};
}  // namespace

int main() {
    // Only the removal decides. A neutral state that failed doesn't keep a controller that is gone.
    assert(pad_removal(0, 0) == PadRemoval::removed);
    assert(pad_removal(-EIO, 0) == PadRemoval::removed);
    assert(pad_removal(0, -EBUSY) == PadRemoval::refused);
    assert(pad_removal(-EIO, -EBUSY) == PadRemoval::refused);

    // The answer: how many went and how many didn't.
    assert(release_answer({}) == "ERR no controller of that device is on the console");
    assert(release_answer({1, 0}) == "OK released=1 refused=0");
    assert(release_answer({2, 1}) == "OK released=2 refused=1");
    assert(release_answer({0, 2}) == "ERR the console didn't remove 2 controller(s) of that device; still on it, try again");
    assert(release_answer({-1, -3}) == "ERR no controller of that device is on the console");

    // A slot that doesn't wait tries nothing.
    {
        Flags pad;
        assert(!pad.state(true));
    }

    // Released with nothing held: the first new press brings it back, a state without one doesn't.
    {
        Flags pad;
        pad_released(pad.slot(), false);
        assert(pad.waiting && pad.released && !pad.gate.waits_for_neutral());
        assert(!pad.state(false));
        assert(pad.state(true));
        pad_opened(pad.slot());
        assert(!pad.waiting && !pad.watching && !pad.released && !pad.gate.retries());
    }

    // Released while its client held something: that press's next packets don't bring it back, however many come. It
    // takes a state with nothing held, and then a new press.
    {
        Flags pad;
        pad_released(pad.slot(), true);
        assert(pad.gate.waits_for_neutral());
        assert(!pad.state(true) && !pad.state(true));
        assert(pad.gate.waits_for_neutral());
        assert(!pad.state(false));
        assert(!pad.gate.waits_for_neutral());
        assert(pad.state(true));
    }

    // Released while Select is held, and Sunshine's timer for a held Select fires (input.cpp): it lets Select go and
    // presses PS on the client's behalf, two states the client never sent, then lets PS go 100 ms later. None of them is
    // the client letting go: the controller stays off while Select is physically down.
    {
        Flags pad;
        pad_released(pad.slot(), true);
        assert(!pad.state(false, false));  // Select up, made up: everything else was already up
        assert(!pad.state(true, false));   // PS down, made up
        pad.now += 100ms;
        assert(!pad.state(false, false));  // PS up, made up
        assert(pad.waiting && pad.released && pad.gate.waits_for_neutral());
        // The client's own next packets while Select is still down change nothing either.
        assert(!pad.state(true));
        // Select is let go for real, then pressed anew: that brings it back.
        assert(!pad.state(false));
        assert(!pad.gate.waits_for_neutral());
        pad.now += 2s;
        assert(pad.state(true));
    }

    // A state Sunshine made up never adds a controller, also on a slot that waits with nothing held: a session's reset
    // or a timer is no press.
    {
        Flags pad;
        pad_released(pad.slot(), false);
        assert(!pad.state(true, false));
        assert(pad.waiting);
        assert(pad.state(true));
    }

    // Adding it again fails for a moment: the released slot keeps waiting, and tries again a second later, not sooner.
    {
        Flags pad;
        pad_released(pad.slot(), false);
        assert(pad.state(true));
        pad_open_failed(pad.slot());
        assert(pad.waiting && pad.released);
        pad.now += 300ms;
        assert(!pad.state(true));
        pad.now += 800ms;
        assert(pad.state(true));
        pad_opened(pad.slot());
        assert(!pad.waiting && !pad.released);
    }

    // Released, then its device has no profile for it at the next press (shown as watching), then a try fails, then one
    // works: watching -> failed -> opened. It keeps trying all along, at most once a second, until it is on the console.
    {
        Flags pad;
        pad_released(pad.slot(), false);
        assert(pad.state(true));
        pad_watches(pad.slot());
        assert(pad.waiting && pad.watching && !pad.released);  // the page shows a spectator
        pad.now += 500ms;
        assert(!pad.state(true));  // within the second
        pad.now += 600ms;
        assert(pad.state(true));
        pad_open_failed(pad.slot());
        assert(pad.waiting && pad.watching);  // still waiting: Sunshine would never announce this controller again
        pad.now += 200ms;
        assert(!pad.state(true));
        pad.now += 900ms;
        assert(pad.state(true));
        pad_open_failed(pad.slot());
        assert(pad.waiting);
        pad.now += 1100ms;
        assert(pad.state(true));
        pad_opened(pad.slot());
        assert(!pad.waiting && !pad.watching && !pad.released && !pad.gate.retries());
        // On the console again: a later failure is that of a slot that was never released.
    }

    // A slot whose controller was never on the console (announced, or watching from the start) gives up when adding it
    // fails, as before.
    {
        Flags announced;
        announced.waiting = true;
        assert(announced.state(true));
        pad_open_failed(announced.slot());
        assert(!announced.waiting && !announced.watching);

        Flags watcher;
        watcher.waiting = watcher.watching = true;
        assert(watcher.state(true));
        pad_watches(watcher.slot());
        assert(watcher.waiting && watcher.watching);
        watcher.now += 1100ms;
        assert(watcher.state(true));
        pad_open_failed(watcher.slot());
        assert(!watcher.waiting && !watcher.watching);
    }

    // A controller lost in a profile switch whose way back failed too: the player still holds the switch. The slot waits,
    // shown as watching; letting go and pressing adds the controller again, and a failure keeps it trying.
    {
        Flags pad;
        pad_lost(pad.slot(), true);
        assert(pad.waiting && pad.watching && !pad.released);
        assert(!pad.state(true));   // the switch still held
        assert(!pad.state(false));  // let go
        assert(pad.state(true));    // a new press tries
        pad_open_failed(pad.slot());
        assert(pad.waiting);  // it keeps trying
        pad.now += 1100ms;
        assert(pad.state(true));
        pad_opened(pad.slot());
        assert(!pad.waiting && !pad.watching && !pad.released && !pad.gate.retries());

        Flags idle;
        pad_lost(idle.slot(), false);
        assert(idle.state(true));  // nothing was held: the next press tries at once
    }

    // A slot freed and given to a new controller starts anew.
    {
        Flags pad;
        pad_released(pad.slot(), true);
        pad.gate.clear();
        assert(!pad.gate.retries() && !pad.gate.waits_for_neutral());
    }
    return 0;
}
