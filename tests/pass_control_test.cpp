// SPDX-License-Identifier: GPL-3.0-only
// Passing the controller (input/pass_control.hpp): the chords, the request, its answers, the turn and how each ends. The
// platform (input_pass_ps5.cpp) calls these same functions; time is a number the test moves.
#include "input/pass_control.hpp"
#include <cassert>
#include <string>
#include <vector>
using namespace prospero;
using namespace std::chrono_literals;
using clock_type = pass::clock;
using Hand = PassStep::Hand;

namespace {
constexpr uint32_t up = moonlight::dpad_up, down = moonlight::dpad_down, square = moonlight::x, triangle = moonlight::y;
constexpr uint32_t cross = moonlight::a, r1 = moonlight::right_button;
const clock_type::time_point t0 = clock_type::time_point() + 1h;

// Slots: 0 the holder's pad (device "holder"), 2 and 3 watching slots of two other devices.
constexpr int holder_slot = 0, guest_slot = 2, other_slot = 3;

PassAsk asking(int slot, const std::string &device, bool watches = true) {
    PassAsk asked;
    asked.slot = slot;
    asked.device = device;
    asked.watches = watches;
    asked.holder_kind = PassAsk::Holder::stream;
    asked.holder = holder_slot;
    asked.holder_device = "holder";
    return asked;
}

bool notice(const PassStep &step, PassNotice kind) { return step.notice && *step.notice == kind; }
bool quiet(const PassStep &step) { return !step.notice && step.hand == Hand::none; }

// A controller as its client sends it: a list of states at times.
struct Pad {
    PassControl<16> &pass;
    int nr;
    PassStep last;
    void at(clock_type::time_point now, uint32_t buttons) { last = pass.state(static_cast<std::size_t>(nr), buttons, now); }
};

// A request from guest_slot, pending at t0.
void pending(PassControl<16> &pass) {
    const PassStep step = pass.ask(asking(guest_slot, "guest"), t0);
    assert(notice(step, PassNotice::asked) && step.hand == Hand::none);
    assert(step.guest == guest_slot && step.holder == holder_slot && step.guest_device == "guest" &&
           step.holder_device == "holder");
    assert(pass.current() == PassState::pending);
}

// pending, then the holder's hold accepts it: the turn runs from t0 + 5 s.
void turn(PassControl<16> &pass) {
    pending(pass);
    Pad holder{pass, holder_slot, {}};
    holder.at(t0 + 1s, up | square);
    assert(quiet(pass.tick(t0 + 3s)));
    const PassStep step = pass.tick(t0 + 4s);
    assert(step.hand == Hand::to_guest && notice(step, PassNotice::accepted) && step.turn);
    holder.at(t0 + 5s, 0);
    assert(quiet(holder.last));  // letting go of the accept hold is no tap
    assert(pass.current() == PassState::guest);
}
}  // namespace

int main() {
    // The chords: a tap from none of its buttons down, nothing else pressed, all up within 500 ms of the first going down.
    {
        Chord chord(pass::give_chord);
        assert(!chord.update(up, t0));
        assert(!chord.update(up | square, t0 + 100ms));
        assert(chord.update(0, t0 + 500ms));
        // Too slow.
        assert(!chord.update(up | square, t0 + 1s));
        assert(!chord.update(0, t0 + 1501ms));
        // Up held in play, Square tapped beside it: the press began with Up, long before.
        assert(!chord.update(up, t0 + 2s));
        assert(!chord.update(up | square, t0 + 3s));
        assert(!chord.update(up, t0 + 3100ms));
        assert(!chord.update(0, t0 + 3200ms));
        // Another button meanwhile voids it; triggers and sticks aren't in the buttons.
        assert(!chord.update(up | square | cross, t0 + 4s));
        assert(!chord.update(0, t0 + 4100ms));
        assert(!chord.update(up | square, t0 + 5s));
        assert(!chord.update(up | square | cross, t0 + 5050ms));
        assert(!chord.update(0, t0 + 5100ms));
        // Only one of its buttons: no tap.
        assert(!chord.update(up, t0 + 6s));
        assert(!chord.update(0, t0 + 6100ms));
        // The chord's buttons with nothing else up and down again within the time: a tap, also when one comes up first.
        assert(!chord.update(square, t0 + 7s));
        assert(!chord.update(up | square, t0 + 7100ms));
        assert(!chord.update(up, t0 + 7200ms));
        assert(chord.update(0, t0 + 7300ms));
    }
    {
        // A hold: once per press, until all of its buttons are up; not while another button is down; not from before
        // not_before.
        Chord chord(pass::give_chord);
        chord.update(up | square, t0);
        assert(!chord.held(t0 + 2999ms, pass::accept_hold));
        assert(chord.held(t0 + 3s, pass::accept_hold));
        assert(!chord.held(t0 + 10s, pass::accept_hold));
        chord.update(up, t0 + 11s);
        chord.update(up | square, t0 + 12s);
        assert(!chord.held(t0 + 20s, pass::accept_hold));  // Up never came up: the same press
        chord.update(0, t0 + 21s);
        chord.update(up | square | r1, t0 + 22s);
        assert(!chord.held(t0 + 30s, pass::accept_hold));
        chord.update(up | square, t0 + 31s);  // R1 up: held from here
        assert(!chord.held(t0 + 33s, pass::accept_hold));
        assert(chord.held(t0 + 34s, pass::accept_hold));
        chord.update(0, t0 + 35s);
        chord.update(up | square, t0 + 40s);
        assert(!chord.held(t0 + 50s, pass::accept_hold, t0 + 41s));  // began before
        chord.clear();
        assert(!chord.held(t0 + 60s, pass::accept_hold));
        // Let go between two looks (3.005 s, looked at 2.999 s and 3.010 s): it counts at the next look, complete at 3 s.
        chord.update(up | square, t0 + 100s);
        assert(!chord.held(t0 + 102999ms, pass::accept_hold));
        chord.update(0, t0 + 103005ms);
        assert(chord.held_at(t0 + 103010ms, pass::accept_hold) == t0 + 103s);
        assert(!chord.held(t0 + 103020ms, pass::accept_hold));  // once
        // A stretch too short, or from before not_before, is dropped at the look.
        chord.update(up | square, t0 + 110s);
        chord.update(0, t0 + 112s);
        assert(!chord.held(t0 + 112010ms, pass::accept_hold));
        chord.update(up | square, t0 + 120s);
        chord.update(0, t0 + 124s);
        assert(!chord.held(t0 + 124010ms, pass::accept_hold, t0 + 121s));
        // Ended by another button coming (R1): the 3 s before it count, once; Square again after R1 doesn't count again.
        chord.update(up | square, t0 + 130s);
        chord.update(up | square | r1, t0 + 133500ms);
        chord.update(up | square, t0 + 134s);
        assert(chord.held_at(t0 + 134010ms, pass::accept_hold) == t0 + 133s);
        assert(!chord.held(t0 + 140s, pass::accept_hold));  // the same press, down again since: it counted
    }
    // A press of Up, Triangle or both alone is part of the ask chord: the watching notice isn't posted for it.
    assert(pass::part_of_ask(up) && pass::part_of_ask(triangle) && pass::part_of_ask(up | triangle));
    assert(!pass::part_of_ask(0) && !pass::part_of_ask(up | cross) && !pass::part_of_ask(square));
    assert(pass::part_of_ask(up | moonlight::switch_seat));  // not a button of the controller's
    // The combos by position: Moonlight's Y is Triangle, its X Square.
    static_assert(pass::ask_chord == (moonlight::dpad_up | moonlight::y));
    static_assert(pass::give_chord == (moonlight::dpad_up | moonlight::x));
    static_assert(pass::decline_chord == (moonlight::dpad_down | moonlight::x));

    // The guest's ask: Up+Triangle held 2 s, once per hold, for any slot (the platform decides who may).
    {
        PassControl<16> pass;
        Pad guest{pass, guest_slot, {}};
        guest.at(t0, up | triangle);
        assert(pass.asking(t0 + 1999ms).empty());
        const auto slots = pass.asking(t0 + 2s);
        assert(slots.size() == 1 && slots[0] == guest_slot);
        assert(pass.asking(t0 + 5s).empty());
        guest.at(t0 + 6s, 0);
        guest.at(t0 + 7s, up | triangle);
        assert(pass.asking(t0 + 9s).size() == 1);
        // Slots out of range are ignored.
        assert(quiet(pass.state(16, up | triangle, t0)));
    }

    // Who may ask: a watching slot of a device with a certificate, not the holder's own device; a controller at the console
    // or nobody to pass from says so at most once per 20 s.
    {
        PassControl<16> pass;
        assert(quiet(pass.ask(asking(guest_slot, "guest", false), t0)));  // a player's Up+Triangle in a game
        assert(quiet(pass.ask(asking(guest_slot, ""), t0)));
        assert(quiet(pass.ask(asking(-1, "guest"), t0)) && quiet(pass.ask(asking(16, "guest"), t0)));
        assert(quiet(pass.ask(asking(guest_slot, "holder"), t0)));  // a second controller of the holder's device
        PassAsk console = asking(guest_slot, "guest");
        console.holder_kind = PassAsk::Holder::console;
        console.holder = -1;
        assert(notice(pass.ask(console, t0), PassNotice::at_console));
        assert(quiet(pass.ask(console, t0 + 19s)));
        assert(notice(pass.ask(console, t0 + 20s), PassNotice::at_console));
        PassAsk none = asking(other_slot, "other");
        none.holder_kind = PassAsk::Holder::none;
        assert(notice(pass.ask(none, t0), PassNotice::nobody));
        assert(quiet(pass.ask(none, t0 + 10s)));
        PassAsk lost = asking(other_slot, "other");
        lost.holder = 16;
        assert(quiet(pass.ask(lost, t0 + 11s)));  // the holder out of range counts as none, still within the 20 s
        assert(pass.current() == PassState::idle);
        // None of these started a cooldown.
        pending(pass);
    }

    // Accept by the holder's hold of Up+Square for 3 s; a hold that began before the request doesn't count.
    {
        PassControl<16> pass;
        Pad holder{pass, holder_slot, {}};
        holder.at(t0 - 1s, up | square);
        pending(pass);
        assert(quiet(pass.tick(t0 + 10s)));
        holder.at(t0 + 11s, 0);
        holder.at(t0 + 12s, up | square);
        assert(quiet(pass.tick(t0 + 14s)));
        const PassStep step = pass.tick(t0 + 15s);
        assert(step.hand == Hand::to_guest && notice(step, PassNotice::accepted) && step.guest == guest_slot &&
               step.holder == holder_slot);
        assert(pass.drives(guest_slot) && pass.withheld(holder_slot) && !pass.waits(guest_slot));
        assert(!pass.drives(holder_slot) && !pass.withheld(guest_slot));
        assert(pass.feedback_slot(holder_slot) == guest_slot && pass.feedback_slot(guest_slot) == guest_slot);
        assert(pass.feedback_slot(other_slot) == other_slot);
        assert(pass.seconds_left(t0 + 15s) == -1);
    }
    // Another slot's hold doesn't accept; the guest's own Up+Square doesn't either.
    {
        PassControl<16> pass;
        pending(pass);
        Pad guest{pass, guest_slot, {}}, other{pass, other_slot, {}};
        guest.at(t0 + 1s, up | square);
        other.at(t0 + 1s, up | square);
        assert(quiet(pass.tick(t0 + 10s)));
        assert(pass.current() == PassState::pending && pass.waits(guest_slot) && !pass.drives(guest_slot));
        assert(pass.feedback_slot(holder_slot) == holder_slot);
    }
    // Decline by a tap of Down+Square, only by the holder and only while the request waits.
    {
        PassControl<16> pass;
        Pad holder{pass, holder_slot, {}}, guest{pass, guest_slot, {}};
        holder.at(t0 - 1s, down | square);
        holder.at(t0 - 900ms, 0);
        assert(quiet(holder.last));  // no request yet
        pending(pass);
        guest.at(t0 + 1s, down | square);
        guest.at(t0 + 1100ms, 0);
        assert(quiet(guest.last));
        holder.at(t0 + 2s, down | square);
        holder.at(t0 + 2300ms, 0);
        assert(notice(holder.last, PassNotice::declined) && holder.last.hand == Hand::none && !holder.last.turn);
        assert(holder.last.guest == guest_slot && holder.last.guest_device == "guest");
        assert(pass.current() == PassState::idle && pass.guest() == -1 && pass.holder() == -1);
        // A held Down+Square is no tap.
        PassControl<16> held;
        pending(held);
        assert(quiet(held.state(holder_slot, down | square, t0 + 1s)));
        assert(quiet(held.state(holder_slot, 0, t0 + 2s)));
        assert(held.current() == PassState::pending);
        // The holder's Up+Square tap while it waits does nothing.
        assert(quiet(held.state(holder_slot, up | square, t0 + 3s)));
        assert(quiet(held.state(holder_slot, 0, t0 + 3100ms)));
        assert(held.current() == PassState::pending);
    }
    // 90 s to answer, then it expires; the seconds left count down, rounded up. The deadline itself (t0 + 90 s) belongs to
    // the request: it expires at the first look after it.
    {
        PassControl<16> pass;
        pending(pass);
        assert(pass.seconds_left(t0) == 90 && pass.seconds_left(t0 + 500ms) == 90 && pass.seconds_left(t0 + 1s) == 89);
        assert(quiet(pass.tick(t0 + 89s)));
        assert(pass.seconds_left(t0 + 89900ms) == 1);
        assert(quiet(pass.tick(t0 + 90s)) && pass.current() == PassState::pending && pass.seconds_left(t0 + 90s) == 0);
        assert(pass.seconds_left(t0 + 90010ms) == 0);  // past it, until a look ends it
        const PassStep step = pass.tick(t0 + 90s + 1ms);
        assert(notice(step, PassNotice::expired) && step.hand == Hand::none && step.guest_device == "guest");
        assert(pass.current() == PassState::idle && pass.seconds_left(t0 + 90s) == -1);
        assert(quiet(pass.tick(t0 + 200s)));
    }
    // The deadline wins over a poll that looks late: an accept hold counts when it was complete (its start + 3 s) at or
    // before the deadline, whenever the poll sees it, and not when it was complete only after it.
    {
        // Began 87.005 s after the request: complete at 90.005 s. The poll's next look is at 90.010 s (none at 90.000 s).
        PassControl<16> late;
        pending(late);
        Pad holder{late, holder_slot, {}};
        holder.at(t0 + 87005ms, up | square);
        assert(quiet(late.tick(t0 + 89990ms)));
        const PassStep step = late.tick(t0 + 90010ms);
        assert(notice(step, PassNotice::expired) && step.hand == Hand::none && late.current() == PassState::idle);
        // Began at 87 s: complete exactly at the deadline, seen only at 90.010 s: it accepted.
        PassControl<16> exact;
        pending(exact);
        Pad on_time{exact, holder_slot, {}};
        on_time.at(t0 + 87s, up | square);
        assert(quiet(exact.tick(t0 + 89990ms)));
        const PassStep accepted = exact.tick(t0 + 90010ms);
        assert(accepted.hand == Hand::to_guest && notice(accepted, PassNotice::accepted) && exact.drives(guest_slot));
        // Complete at 89.95 s and let go at 89.96 s, between two looks: still accepted at the look after the deadline.
        PassControl<16> between;
        pending(between);
        Pad quick{between, holder_slot, {}};
        quick.at(t0 + 86950ms, up | square);
        assert(quiet(between.tick(t0 + 89940ms)));
        quick.at(t0 + 89960ms, 0);
        assert(quick.last.hand == Hand::to_guest && notice(quick.last, PassNotice::accepted));  // seen as it came up
        assert(between.current() == PassState::guest);
        // Any client's state is a look as well: complete at 89.95 s, another's state at 89.97 s accepts.
        PassControl<16> other;
        pending(other);
        Pad holding{other, holder_slot, {}};
        holding.at(t0 + 86950ms, up | square);
        assert(other.state(guest_slot, 0, t0 + 89970ms).hand == Hand::to_guest);
    }
    // A hold let go between two looks still counts: the accept hold (3.005 s, the poll's looks at 2.999 s and 3.010 s), and
    // the ask hold the same way.
    {
        PassControl<16> pass;
        pending(pass);
        Pad holder{pass, holder_slot, {}};
        holder.at(t0 + 10s, up | square);
        assert(quiet(pass.tick(t0 + 12999ms)));
        holder.at(t0 + 13005ms, 0);  // let go after its 3 s: it counted as it came up
        assert(holder.last.hand == Hand::to_guest && pass.current() == PassState::guest);
        // The ask hold: 2.005 s, let go between the poll's looks.
        PassControl<16> asks;
        Pad guest{asks, guest_slot, {}};
        guest.at(t0, up | triangle);
        assert(asks.asking(t0 + 1999ms).empty());
        guest.at(t0 + 2005ms, 0);
        assert(asks.asking(t0 + 2010ms) == std::vector<int>{guest_slot});
        assert(asks.asking(t0 + 2020ms).empty());  // once
        // Shorter than the hold: nothing.
        guest.at(t0 + 3s, up | triangle);
        guest.at(t0 + 4900ms, 0);
        assert(asks.asking(t0 + 5s).empty());
    }
    // A web answer or a decline tap after the deadline: the expired request, no handover. At the deadline: in time.
    {
        PassControl<16> pass;
        pending(pass);
        PassAnswer result{};
        PassStep step = pass.answer(PassAction::accept, "guest", result, t0 + 90s + 1ms);
        assert(result == PassAnswer::expired && notice(step, PassNotice::expired) && step.hand == Hand::none);
        assert(pass.current() == PassState::idle && !pass.drives(guest_slot));
        assert(pass_answer_line(PassAction::accept, result) == "ERR the request for the controller expired");
        PassControl<16> decline;
        pending(decline);
        step = decline.answer(PassAction::decline, "guest", result, t0 + 95s);
        assert(result == PassAnswer::expired && notice(step, PassNotice::expired));
        PassControl<16> take;
        pending(take);
        step = take.answer(PassAction::take_back, "guest", result, t0 + 95s);  // nothing was passed: the request expired
        assert(result == PassAnswer::not_passed && notice(step, PassNotice::expired) && take.current() == PassState::idle);
        PassControl<16> exact;
        pending(exact);
        step = exact.answer(PassAction::accept, "guest", result, t0 + 90s);
        assert(result == PassAnswer::done && step.hand == Hand::to_guest);
        // The holder's tap of Down+Square that came up after the deadline: expired, not declined.
        PassControl<16> tap;
        pending(tap);
        Pad holder{tap, holder_slot, {}};
        holder.at(t0 + 89900ms, down | square);
        holder.at(t0 + 90100ms, 0);
        assert(notice(holder.last, PassNotice::expired) && tap.current() == PassState::idle);
        // A web Decline while the holder's hold had already accepted (complete, not yet seen by a look): the accept stands.
        PassControl<16> race;
        pending(race);
        Pad held{race, holder_slot, {}};
        held.at(t0 + 10s, up | square);
        step = race.answer(PassAction::decline, "guest", result, t0 + 13005ms);
        assert(result == PassAnswer::nothing_waits && step.hand == Hand::to_guest && race.current() == PassState::guest);
        // An answer naming another device while the clock settles: another device's request, whatever the clock did.
        PassControl<16> stale;
        pending(stale);
        Pad hold{stale, holder_slot, {}};
        hold.at(t0 + 10s, up | square);
        step = stale.answer(PassAction::accept, "other", result, t0 + 13005ms);
        assert(result == PassAnswer::other_guest && step.hand == Hand::to_guest && stale.current() == PassState::guest);
        PassControl<16> stale_late;
        pending(stale_late);
        step = stale_late.answer(PassAction::accept, "other", result, t0 + 95s);
        assert(result == PassAnswer::other_guest && notice(step, PassNotice::expired));
    }

    // Take back: a tap of Up+Square by the holder, any time in the turn, no cooldown; the holder's other taps and the
    // guest's do nothing.
    {
        PassControl<16> pass;
        turn(pass);
        Pad holder{pass, holder_slot, {}}, guest{pass, guest_slot, {}};
        guest.at(t0 + 6s, up | square);
        guest.at(t0 + 6100ms, 0);
        assert(quiet(guest.last));
        holder.at(t0 + 7s, down | square);
        holder.at(t0 + 7100ms, 0);
        assert(quiet(holder.last) && pass.current() == PassState::guest);
        holder.at(t0 + 8s, up | square);
        holder.at(t0 + 8200ms, 0);
        assert(holder.last.hand == Hand::to_holder && notice(holder.last, PassNotice::taken_back) && holder.last.turn);
        assert(holder.last.guest == guest_slot && holder.last.holder == holder_slot);
        assert(pass.current() == PassState::idle && !pass.drives(guest_slot) && !pass.withheld(holder_slot));
        // The guest asks again at once: its cooldown runs from its request at t0.
        PassStep again = pass.ask(asking(guest_slot, "guest"), t0 + 9s);
        assert(notice(again, PassNotice::wait) && again.seconds == 81);
        assert(quiet(pass.ask(asking(guest_slot, "guest"), t0 + 10s)));  // told once per wait
        assert(notice(pass.ask(asking(guest_slot, "guest"), t0 + 90s), PassNotice::asked));
        // And the holder takes it back again at once after a new accept.
        holder.at(t0 + 91s, up | square);
        assert(pass.tick(t0 + 94s).hand == Hand::to_guest);
        holder.at(t0 + 95s, 0);
        holder.at(t0 + 95100ms, up | square);
        holder.at(t0 + 95200ms, 0);
        assert(holder.last.hand == Hand::to_holder);
    }

    // The cooldown goes by the device, not the slot, and counts from the request even when it was declined or expired.
    {
        PassControl<16> pass;
        pending(pass);
        Pad holder{pass, holder_slot, {}};
        holder.at(t0 + 10s, down | square);
        holder.at(t0 + 10100ms, 0);
        assert(notice(holder.last, PassNotice::declined));
        // Its wait, for the watching notice's hint: by the device, from its request.
        assert(!pass.may_ask_again("guest", t0 + 89s) && pass.may_ask_again("guest", t0 + 90s));
        assert(pass.may_ask_again("other", t0 + 11s));
        // The same device from another slot (it reconnected).
        PassStep step = pass.ask(asking(other_slot, "guest"), t0 + 89s);
        assert(notice(step, PassNotice::wait) && step.seconds == 1);
        // Exactly 90 s after its request it may ask again.
        assert(notice(pass.ask(asking(other_slot, "guest"), t0 + 90s), PassNotice::asked));
        assert(pass.guest() == other_slot);
        holder.at(t0 + 95s, down | square);
        holder.at(t0 + 95100ms, 0);
        assert(notice(holder.last, PassNotice::declined));
        // Told again in a new wait, once.
        step = pass.ask(asking(other_slot, "guest"), t0 + 100s);
        assert(notice(step, PassNotice::wait) && step.seconds == 80);
        assert(quiet(pass.ask(asking(other_slot, "guest"), t0 + 110s)));
        // An expired one counts from its request too: its 90 s to answer are its wait, so it may ask again as it expires,
        // and not before.
        assert(notice(pass.ask(asking(other_slot, "guest"), t0 + 180s), PassNotice::asked));
        assert(quiet(pass.tick(t0 + 269s)));
        assert(quiet(pass.ask(asking(other_slot, "guest"), t0 + 269500ms)));  // its own request still waits
        assert(quiet(pass.tick(t0 + 270s)));  // its deadline, still its own
        assert(notice(pass.tick(t0 + 270s + 1ms), PassNotice::expired));
        assert(notice(pass.ask(asking(other_slot, "guest"), t0 + 270s + 1ms), PassNotice::asked));
    }

    // One request at a time: others get at most one "already waiting" per 20 s, and that doesn't count as their request.
    {
        PassControl<16> pass;
        pending(pass);
        assert(notice(pass.ask(asking(other_slot, "other"), t0 + 1s), PassNotice::busy));
        assert(quiet(pass.ask(asking(other_slot, "other"), t0 + 20s)));
        assert(notice(pass.ask(asking(other_slot, "other"), t0 + 21s), PassNotice::busy));
        assert(pass.guest() == guest_slot && pass.guest_device() == "guest");
        // The guest's own ask again while its request waits: nothing.
        assert(quiet(pass.ask(asking(guest_slot, "guest"), t0 + 2s)));
        // Once the request is answered, the other device may ask at once.
        Pad holder{pass, holder_slot, {}};
        holder.at(t0 + 30s, down | square);
        holder.at(t0 + 30100ms, 0);
        assert(notice(pass.ask(asking(other_slot, "other"), t0 + 31s), PassNotice::asked));
    }
    // While a turn runs, another device is told the controller is passed already; the driving guest's ask does nothing.
    {
        PassControl<16> pass;
        turn(pass);
        assert(notice(pass.ask(asking(other_slot, "other"), t0 + 6s), PassNotice::passed));
        assert(quiet(pass.ask(asking(other_slot, "other"), t0 + 7s)));
        assert(quiet(pass.ask(asking(guest_slot, "guest"), t0 + 200s)));
        assert(pass.current() == PassState::guest);
    }

    // The guest leaving: a waiting request ends; a turn ends and the holder drives again. Coming back doesn't resume it.
    {
        PassControl<16> pass;
        pending(pass);
        PassStep step = pass.slot_gone(guest_slot);
        assert(notice(step, PassNotice::guest_left) && step.hand == Hand::none && !step.turn);
        assert(pass.current() == PassState::idle);
    }
    {
        PassControl<16> pass;
        turn(pass);
        PassStep step = pass.slot_gone(guest_slot);
        assert(notice(step, PassNotice::guest_left) && step.hand == Hand::to_holder && step.turn && step.holder == holder_slot);
        assert(pass.current() == PassState::idle && !pass.withheld(holder_slot));
        // Back in a slot of its own: it asks anew, and the cooldown from its last request holds.
        assert(notice(pass.ask(asking(other_slot, "guest"), t0 + 10s), PassNotice::wait));
        // A slot that isn't part of it going changes nothing; its chords start anew.
        pending(pass = PassControl<16>{});
        Pad other{pass, other_slot, {}};
        other.at(t0 + 1s, up | triangle);
        assert(quiet(pass.slot_gone(other_slot)));
        assert(pass.asking(t0 + 5s).empty());
        assert(pass.current() == PassState::pending);
        assert(quiet(pass.slot_gone(16)));
    }
    // The holder's controller going (it left, was released, switched profile, or no longer plays as the profile in front):
    // a request ends, a turn ends without a pad to give back to.
    {
        PassControl<16> pass;
        pending(pass);
        assert(quiet(pass.pad_gone(other_slot)));
        PassStep step = pass.pad_gone(holder_slot);
        assert(notice(step, PassNotice::holder_gone) && step.hand == Hand::none && !step.turn);
        assert(quiet(pass.pad_gone(holder_slot)));
        turn(pass = PassControl<16>{});
        step = pass.slot_gone(holder_slot);
        assert(notice(step, PassNotice::holder_gone) && step.hand == Hand::ended && step.turn && step.guest == guest_slot);
        assert(pass.current() == PassState::idle && !pass.drives(guest_slot));
    }

    // The web page's buttons: for the request or turn of that device only.
    {
        PassControl<16> pass;
        PassAnswer result{};
        assert(quiet(pass.answer(PassAction::accept, "guest", result, t0 + 1s)) && result == PassAnswer::nothing_waits);
        assert(quiet(pass.answer(PassAction::decline, "guest", result, t0 + 2s)) && result == PassAnswer::nothing_waits);
        assert(quiet(pass.answer(PassAction::take_back, "guest", result, t0 + 3s)) && result == PassAnswer::not_passed);
        pending(pass);
        assert(quiet(pass.answer(PassAction::accept, "other", result, t0 + 1s)) && result == PassAnswer::other_guest);
        assert(quiet(pass.answer(PassAction::accept, "", result, t0 + 1s)) && result == PassAnswer::other_guest);
        assert(quiet(pass.answer(PassAction::take_back, "guest", result, t0 + 3s)) && result == PassAnswer::not_passed);
        PassStep step = pass.answer(PassAction::accept, "guest", result, t0 + 1s);
        assert(result == PassAnswer::done && step.hand == Hand::to_guest && notice(step, PassNotice::accepted));
        assert(quiet(pass.answer(PassAction::decline, "guest", result, t0 + 2s)) && result == PassAnswer::nothing_waits);
        assert(quiet(pass.answer(PassAction::take_back, "other", result, t0 + 3s)) && result == PassAnswer::other_guest);
        step = pass.answer(PassAction::take_back, "guest", result, t0 + 3s);
        assert(result == PassAnswer::done && step.hand == Hand::to_holder && notice(step, PassNotice::taken_back));
        pending(pass = PassControl<16>{});
        step = pass.answer(PassAction::decline, "guest", result, t0 + 2s);
        assert(result == PassAnswer::done && step.hand == Hand::none && notice(step, PassNotice::declined));
        assert(pass.current() == PassState::idle);
    }
    assert(parse_pass_action("ACCEPT") == PassAction::accept && parse_pass_action("decline") == PassAction::decline);
    assert(parse_pass_action("TAKEBACK") == PassAction::take_back && parse_pass_action("take_back") == PassAction::take_back);
    assert(!parse_pass_action("") && !parse_pass_action("Accept") && !parse_pass_action("back"));
    assert(pass_answer_line(PassAction::accept, PassAnswer::done) == "OK accepted");
    assert(pass_answer_line(PassAction::decline, PassAnswer::done) == "OK declined");
    assert(pass_answer_line(PassAction::take_back, PassAnswer::done) == "OK taken back");
    assert(pass_answer_line(PassAction::accept, PassAnswer::nothing_waits) == "ERR no request for the controller is waiting");
    assert(pass_answer_line(PassAction::accept, PassAnswer::other_guest) == "ERR another device's request is the one waiting");
    assert(pass_answer_line(PassAction::take_back, PassAnswer::other_guest) == "ERR another device has the controller");
    assert(pass_answer_line(PassAction::take_back, PassAnswer::not_passed) == "ERR the controller isn't passed");

    // A web page's Accept while the holder presses Up+Square in play: letting go right after is no take back (the press
    // began before the turn); a new tap is. A Down+Square tap begun before the request doesn't decline it either.
    {
        PassControl<16> pass;
        pending(pass);
        Pad holder{pass, holder_slot, {}};
        holder.at(t0 + 10s, up | square);
        PassAnswer result{};
        assert(pass.answer(PassAction::accept, "guest", result, t0 + 10200ms).hand == Hand::to_guest);
        holder.at(t0 + 10300ms, 0);
        assert(quiet(holder.last) && pass.current() == PassState::guest);
        holder.at(t0 + 11s, up | square);
        holder.at(t0 + 11100ms, 0);
        assert(notice(holder.last, PassNotice::taken_back));
        PassControl<16> early;
        Pad tapping{early, holder_slot, {}};
        tapping.at(t0 - 100ms, down | square);
        pending(early);
        tapping.at(t0 + 200ms, 0);
        assert(quiet(tapping.last) && early.current() == PassState::pending);
    }

    // The guest's device while its request waits or its turn runs: its other slots stay out (no controller of it joins the
    // console), and none of them asks again or hears "already waiting" about its own request. Others aren't touched.
    {
        PassControl<16> pass;
        constexpr int second = 5;  // a second controller of the guest's device
        assert(!pass.guest_device_is("guest") && !pass.stays_out(second, "guest"));
        pending(pass);
        assert(pass.guest_device_is("guest") && !pass.guest_device_is("other") && !pass.guest_device_is(""));
        assert(pass.stays_out(guest_slot, "guest") && pass.stays_out(second, "guest"));
        assert(!pass.stays_out(other_slot, "other") && !pass.stays_out(holder_slot, "holder"));
        assert(quiet(pass.ask(asking(second, "guest"), t0 + 1s)));
        assert(pass.current() == PassState::pending && pass.guest() == guest_slot);
        turn(pass = PassControl<16>{});
        assert(!pass.stays_out(guest_slot, "guest") && pass.drives(guest_slot));  // it drives
        assert(pass.stays_out(second, "guest") && pass.stays_out(holder_slot, "holder"));
        assert(quiet(pass.ask(asking(second, "guest"), t0 + 6s)));
        assert(quiet(pass.slot_gone(second)) && pass.current() == PassState::guest);
    }

    // The holder's keyboard and mouse while the guest drives: where they go with the holder's controller (or with none of
    // its device's seated), only what lets go goes on. Its device's keys going with another controller of it, and every
    // other device's, aren't touched; nor anything outside a turn.
    {
        PassControl<16> pass;
        assert(!pass.kbm_withheld("holder", holder_slot, false));
        pending(pass);
        assert(!pass.kbm_withheld("holder", holder_slot, false));  // its accept and decline reach the game
        turn(pass = PassControl<16>{});
        assert(pass.kbm_withheld("holder", holder_slot, false) && pass.kbm_withheld("holder", -1, false));
        assert(!pass.kbm_withheld("holder", holder_slot, true));  // a release
        assert(!pass.kbm_withheld("holder", 7, false));            // with another controller of its device, elsewhere
        assert(!pass.kbm_withheld("guest", guest_slot, false) && !pass.kbm_withheld("", -1, false));
        PassAnswer result{};
        pass.answer(PassAction::take_back, "guest", result, t0 + 9s);
        assert(result == PassAnswer::done && !pass.kbm_withheld("holder", holder_slot, false));
    }

    // The guest device's own keyboard and mouse while its request waits or it drives: none but releases in the holder's
    // profile (5 here) or through the shared ones; in a profile of their own (7) they go on; nothing before or after.
    {
        PassControl<16> pass;
        assert(!pass.guest_kbm_withheld("guest", 5, false, 5, false) && !pass.guest_kbm_withheld("guest", 0, true, 5, false));
        pending(pass);
        assert(pass.guest_kbm_withheld("guest", 5, false, 5, false));
        assert(pass.guest_kbm_withheld("guest", 0, true, 5, false));  // the shared ones: the console's user's
        assert(!pass.guest_kbm_withheld("guest", 5, false, 5, true));  // a release
        assert(!pass.guest_kbm_withheld("guest", 7, false, 5, false));  // a padless seat of its own elsewhere
        assert(!pass.guest_kbm_withheld("guest", 0, false, 5, false));  // nowhere: kbm_for_input drops it anyway
        assert(!pass.guest_kbm_withheld("other", 5, false, 5, false) && !pass.guest_kbm_withheld("holder", 5, true, 5, false));
        assert(!pass.guest_kbm_withheld("", 5, false, 5, false));
        PassAnswer result{};
        pass.answer(PassAction::accept, "guest", result, t0 + 1s);
        assert(pass.guest_kbm_withheld("guest", 5, false, 5, false) && pass.guest_kbm_withheld("guest", 0, true, 5, false));
        pass.answer(PassAction::take_back, "guest", result, t0 + 2s);
        assert(!pass.guest_kbm_withheld("guest", 5, false, 5, false) && !pass.guest_kbm_withheld("guest", 0, true, 5, false));
    }

    // A controller at the console plays as the profile of the host's pad found holding it (shared): refused with a notice
    // at most once per 20 s (with the at_console and unknown ones), and no cooldown for the device, as nothing was asked.
    {
        PassControl<16> pass;
        PassAsk shared = asking(guest_slot, "guest");
        shared.holder_kind = PassAsk::Holder::shared;
        const PassStep step = pass.ask(shared, t0);
        assert(notice(step, PassNotice::shared) && step.hand == Hand::none && step.holder == holder_slot &&
               step.holder_device == "holder" && step.guest == -1);
        assert(pass.current() == PassState::idle && pass.may_ask_again("guest", t0 + 1s) && pass.table_quiet(t0 + 1s));
        assert(quiet(pass.ask(shared, t0 + 10s)));
        PassAsk console = asking(other_slot, "other");
        console.holder_kind = PassAsk::Holder::console;
        assert(quiet(pass.ask(console, t0 + 19s)));  // the same 20 s
        assert(notice(pass.ask(shared, t0 + 20s), PassNotice::shared));
        // The controller at the console went: the next ask is a request at once.
        assert(notice(pass.ask(asking(guest_slot, "guest"), t0 + 21s), PassNotice::asked));
    }

    // What a client holds at a handover, as the console would get it: any button, a trigger from 1, a stick beyond the
    // drift dead zone (stick_drift, 10 %). Stricter than wakes_pad, which only decides whether a controller joins.
    {
        assert(!handover_holds(0, 0, 0, 0, 0, 0, 0));
        assert(handover_holds(cross, 0, 0, 0, 0, 0, 0) && handover_holds(moonlight::home, 0, 0, 0, 0, 0, 0));
        // A trigger resting a few steps above 0 is let go (it would keep the gate shut for the turn); from the threshold on
        // it is held.
        assert(!handover_holds(0, 1, 0, 0, 0, 0, 0) && !handover_holds(0, 0, trigger_threshold - 1, 0, 0, 0, 0));
        assert(handover_holds(0, trigger_threshold, 0, 0, 0, 0, 0) && handover_holds(0, 0, 255, 0, 0, 0, 0));
        assert(!wakes_pad(0, 0, trigger_threshold - 1, 0, 0, 0, 0));
        assert(handover_holds(0, 0, 0, 7000, 0, 0, 0) && !wakes_pad(0, 0, 0, 7000, 0, 0, 0));  // the review's stick
        assert(!handover_holds(0, 0, 0, stick_drift, -stick_drift, stick_drift, -stick_drift));
        assert(handover_holds(0, 0, 0, 0, stick_drift + 1, 0, 0) && handover_holds(0, 0, 0, 0, 0, 0, -stick_drift - 1));
        assert(handover_holds(0, 0, 0, -32768, 0, 0, 0) && handover_holds(0, 0, 0, 0, 0, 32767, 0));
        static_assert(stick_drift < stick_wake);
    }

    // The holder's device reconnecting (another stream of it takes its slot over): a turn ends with the controller back to
    // its slot, a request ends; the notice says it reconnected, not that its controller went.
    {
        PassControl<16> pass;
        turn(pass);
        PassStep step = pass.slot_gone(holder_slot, true);
        assert(notice(step, PassNotice::holder_back) && step.hand == Hand::to_holder && step.turn);
        assert(pass.current() == PassState::idle);
        pending(pass = PassControl<16>{});
        step = pass.slot_gone(holder_slot, true);
        assert(notice(step, PassNotice::holder_back) && step.hand == Hand::none && !step.turn);
        // The guest reconnecting is its leaving.
        turn(pass = PassControl<16>{});
        assert(notice(pass.slot_gone(guest_slot, true), PassNotice::guest_left));
    }

    // A controller table that can't tell: its own notice, at most once per 20 s together with "at the console"; meanwhile
    // the table needn't be read (table_quiet).
    {
        PassControl<16> pass;
        PassAsk unknown = asking(guest_slot, "guest");
        unknown.holder_kind = PassAsk::Holder::unknown;
        unknown.holder = -1;
        assert(!pass.table_quiet(t0));
        assert(notice(pass.ask(unknown, t0), PassNotice::unknown));
        assert(pass.table_quiet(t0 + 19s) && !pass.table_quiet(t0 + 20s));
        PassAsk console = unknown;
        console.holder_kind = PassAsk::Holder::console;
        assert(quiet(pass.ask(console, t0 + 10s)) && quiet(pass.ask(unknown, t0 + 19s)));
        assert(notice(pass.ask(console, t0 + 20s), PassNotice::at_console));
        assert(pass.table_quiet(t0 + 39s));
        // Nobody to pass from has its own 20 s.
        PassAsk none = unknown;
        none.holder_kind = PassAsk::Holder::none;
        assert(notice(pass.ask(none, t0 + 21s), PassNotice::nobody));
        assert(pass.current() == PassState::idle);
    }

    // The net under a request or turn: the holder's controller went, its device's stream ended with the controller kept,
    // or it plays as another profile than the one in front (moved, or one the console gave it unbound). What the console
    // didn't say leaves it be.
    assert(holder_check(true, true, 5, 5) == HolderCheck::holds);
    assert(holder_check(false, true, 5, 5) == HolderCheck::pad_gone && holder_check(false, false, 0, 0) == HolderCheck::pad_gone);
    assert(holder_check(true, false, 5, 5) == HolderCheck::left);
    assert(holder_check(true, true, 5, 6) == HolderCheck::other_front);
    assert(holder_check(true, false, 5, 6) == HolderCheck::other_front);  // not held back a look by the ended stream
    assert(holder_check(true, true, 0, 6) == HolderCheck::holds && holder_check(true, true, 5, 0) == HolderCheck::holds);
    // The console gives the holder's controller to nobody (a successful read): it no longer plays (the platform counts it
    // at the second look). Not without a profile in front, and another profile in front still comes first.
    assert(holder_check(true, true, 5, 0, true) == HolderCheck::nobody);
    assert(holder_check(true, false, 5, 0, true) == HolderCheck::nobody);
    assert(holder_check(true, true, 0, 0, true) == HolderCheck::holds);
    assert(holder_check(false, true, 5, 0, true) == HolderCheck::pad_gone);
    assert(holder_check(true, true, 5, 6, true) == HolderCheck::other_front);
    {
        const std::vector<std::string> streaming{"a", "b"};
        assert(still_streams(streaming, true, "a") && !still_streams(streaming, true, "c"));
        assert(still_streams(streaming, false, "c") && still_streams({}, false, "c"));  // not read yet
        assert(still_streams(streaming, true, "") && !still_streams({}, true, "a"));
    }

    // Who may ask: only a slot that watches, not released since it joined, of a known device with no controller on the console.
    assert(may_ask(true, true, false, false, true));
    assert(!may_ask(false, true, false, false, true));  // not waiting: it plays
    assert(!may_ask(true, false, false, false, true));  // announced, never tried: its first press may join it
    assert(!may_ask(true, true, true, false, true));  // released from the web page, not joined since
    assert(!may_ask(true, true, false, true, true));  // another controller of its device plays
    assert(!may_ask(true, true, false, false, false));  // a device the host doesn't know
    // The guest's buttons: PS and Create never, everything else as it is.
    assert(guest_buttons(moonlight::home | moonlight::back | moonlight::a) == moonlight::a);
    assert(guest_buttons(pass::chord_buttons) == (pass::chord_buttons & ~(moonlight::home | moonlight::back)));
    assert(guest_buttons(moonlight::touchpad | moonlight::misc | up) == (moonlight::touchpad | moonlight::misc | up));

    // The one who gets the controller waits for a state of its client with nothing held; Sunshine's own states don't count.
    // The platform arms the gate only when the client's last state held something: an idle client's first press goes on.
    {
        bool waits = true;
        assert(!neutral_gate(waits, true, true));
        assert(!neutral_gate(waits, false, false));
        assert(neutral_gate(waits, false, true) && !waits);
        assert(neutral_gate(waits, true, true));
        bool open = false;
        assert(neutral_gate(open, true, false));
        bool idle = false;  // its last state held nothing at the handover
        assert(neutral_gate(idle, true, true) && !idle);
    }

    // The notices.
    {
        PassStep step;
        assert(pass_notice_text(step, "Phone", "User1").empty());
        const auto text = [&](PassNotice kind, bool turn = false, long long seconds = 0) {
            step.notice = kind;
            step.turn = turn;
            step.seconds = seconds;
            return pass_notice_text(step, "Phone", "User1");
        };
        assert(text(PassNotice::asked) ==
               "Phone asks for the controller. User1: hold Up+Square 3 s to accept, tap Down+Square to decline");
        assert(text(PassNotice::accepted) == "User1 passed the controller to Phone. Tap Up+Square to take it back");
        assert(text(PassNotice::declined) == "User1 declined Phone's request for the controller");
        assert(text(PassNotice::expired) == "Phone's request for the controller expired");
        assert(text(PassNotice::taken_back) == "User1 took the controller back from Phone");
        assert(text(PassNotice::guest_left, true) == "Phone left. User1 has the controller again");
        assert(text(PassNotice::guest_left) == "Phone left. Its request for the controller ended");
        assert(text(PassNotice::holder_gone, true) == "User1's controller no longer plays. Phone's turn ended");
        assert(text(PassNotice::holder_gone) == "User1's controller no longer plays. Phone's request ended");
        assert(text(PassNotice::holder_back, true) == "User1 reconnected. Phone's turn ended");
        assert(text(PassNotice::holder_back) == "User1 reconnected. Phone's request ended");
        assert(text(PassNotice::wait, false, 42) == "Wait 42 s to ask for the controller again");
        assert(text(PassNotice::busy) == "A request for the controller is already waiting");
        assert(text(PassNotice::passed) == "The controller is passed already. Ask again once it is back");
        assert(text(PassNotice::at_console) == "Passing the controller from a controller at the console isn't supported yet");
        assert(text(PassNotice::unknown) ==
               "Can't tell whose controller the game reads: no stream's controller plays as the profile in front");
        assert(text(PassNotice::nobody) == "There is no controller to pass: no game in front plays on a stream's controller");
        assert(text(PassNotice::shared) ==
               "Can't tell whose controller the game reads: a controller at the console plays as User1 too");
        assert(pass_hint("User1") == "To ask User1 for the controller, hold Up+Triangle 2 s");
        assert(pass_waits_text("Phone") == "Phone's input waits until a game is in front");
    }
    return 0;
}
