// SPDX-License-Identifier: GPL-3.0-only
// Passing the controller (input/pass_control.hpp): the chords, the request, its answers, the turn and how each ends. The
// platform (input_pass_ps5.cpp) calls these same functions; time is a number the test moves.
#include "input/pass_control.hpp"
#include <cassert>
#include <string>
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
    // 90 s to answer, then it expires; the seconds left count down, rounded up.
    {
        PassControl<16> pass;
        pending(pass);
        assert(pass.seconds_left(t0) == 90 && pass.seconds_left(t0 + 500ms) == 90 && pass.seconds_left(t0 + 1s) == 89);
        assert(quiet(pass.tick(t0 + 89s)));
        assert(pass.seconds_left(t0 + 89900ms) == 1);
        const PassStep step = pass.tick(t0 + 90s);
        assert(notice(step, PassNotice::expired) && step.hand == Hand::none && step.guest_device == "guest");
        assert(pass.current() == PassState::idle && pass.seconds_left(t0 + 90s) == -1);
        assert(quiet(pass.tick(t0 + 200s)));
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
        // An expired one counts the same.
        assert(notice(pass.ask(asking(other_slot, "guest"), t0 + 180s), PassNotice::asked));
        assert(notice(pass.tick(t0 + 270s), PassNotice::expired));
        assert(notice(pass.ask(asking(other_slot, "guest"), t0 + 269s), PassNotice::wait));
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
        assert(quiet(pass.answer(PassAction::accept, "guest", result)) && result == PassAnswer::nothing_waits);
        assert(quiet(pass.answer(PassAction::decline, "guest", result)) && result == PassAnswer::nothing_waits);
        assert(quiet(pass.answer(PassAction::take_back, "guest", result)) && result == PassAnswer::not_passed);
        pending(pass);
        assert(quiet(pass.answer(PassAction::accept, "other", result)) && result == PassAnswer::other_guest);
        assert(quiet(pass.answer(PassAction::accept, "", result)) && result == PassAnswer::other_guest);
        assert(quiet(pass.answer(PassAction::take_back, "guest", result)) && result == PassAnswer::not_passed);
        PassStep step = pass.answer(PassAction::accept, "guest", result);
        assert(result == PassAnswer::done && step.hand == Hand::to_guest && notice(step, PassNotice::accepted));
        assert(quiet(pass.answer(PassAction::decline, "guest", result)) && result == PassAnswer::nothing_waits);
        assert(quiet(pass.answer(PassAction::take_back, "other", result)) && result == PassAnswer::other_guest);
        step = pass.answer(PassAction::take_back, "guest", result);
        assert(result == PassAnswer::done && step.hand == Hand::to_holder && notice(step, PassNotice::taken_back));
        pending(pass = PassControl<16>{});
        step = pass.answer(PassAction::decline, "guest", result);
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
        assert(text(PassNotice::wait, false, 42) == "Wait 42 s to ask for the controller again");
        assert(text(PassNotice::busy) == "A request for the controller is already waiting");
        assert(text(PassNotice::passed) == "The controller is passed already. Ask again once it is back");
        assert(text(PassNotice::at_console) == "Passing the controller from a controller at the console isn't supported yet");
        assert(text(PassNotice::nobody) == "There is no controller to pass: no game in front plays on a stream's controller");
        assert(pass_hint("User1") == "To ask User1 for the controller, hold Up+Triangle 2 s");
        assert(pass_waits_text("Phone") == "Phone's input waits until a game is in front");
    }
    return 0;
}
