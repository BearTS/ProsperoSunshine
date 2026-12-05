// SPDX-License-Identifier: GPL-3.0-only
// Passing the controller between Moonlight devices (GitHub issue 71, a contributor's idea and design): a device whose stream
// only watches asks for the controller the game reads, the player holding it (the holder) accepts or declines, and the
// guest's input then drives the holder's controller until the holder takes it back. The console sees no new device: the
// guest's states go into the holder's virtual pad, in the holder's profile (input_pass_ps5.cpp does that).
//
// Here are the rules, without system calls, with the time passed in, tested in tests/pass_control_test.cpp:
// - One request at a time across all guests, no queue. While one waits or a turn runs, another device's request gets at
//   most one "a request is already waiting" (or "passed already") notice per notice_gap, and doesn't count as a request.
// - The holder has answer_time to answer, then the request expires.
// - A device asks at most once per ask_gap, counted from the request, also when it was declined or expired. That goes by
//   its certificate, not its slot, so a reconnect doesn't reset it, and it lasts for the host process's life. While it
//   waits, it is told how long once.
// - Combos, by position as gamepad_map.hpp maps Moonlight's buttons (its Y is Triangle, its X Square):
//   guest: hold Up+Triangle for ask_hold to ask; holder: hold Up+Square for accept_hold to accept, tap Down+Square to
//   decline, tap Up+Square to take the controller back (any time, no cooldown, no approval).
//   A tap: the chord's buttons go down from none of them down, with no other button pressed meanwhile, and all are up again
//   within tap_time of the first going down. A hold: the chord's buttons down together, nothing else, for the whole time;
//   it counts once until all of the chord's buttons are up, also when they came up between two looks at it (a hold that
//   reached its time and was let go before the next poll). An accept hold counts only when it began after the request (a
//   chord held during play can't accept), a decline tap only when it began after the request, and a take back tap only
//   when it began after the turn did (a press in play that a web page's Accept overtook can't end the turn at once).
//   Triggers and sticks don't void a chord, other buttons do.
// - The deadline wins: an answer counts when it came at or before the request's answer_time ran out, an accept hold when
//   it was complete by then (its start + accept_hold at or before the deadline), whenever the poll sees it. A web answer or
//   a decline tap after the deadline, or a hold complete only after it, gets the expired request and no handover.
// - Only what a client sent counts for a chord (the platform feeds those only): Sunshine's own states (its timer for a
//   held Select, a session's reset) don't.
// - The holder's accept and decline reach the game, as the holder's input passes while a request waits; the take back
//   never does, as the holder's input goes nowhere while the guest drives.
// - The guest leaving ends a request or a turn (the holder drives again); the holder's controller going, its device no
//   longer streaming or reconnecting, or its controller no longer playing as the profile in front, ends it as well. A
//   guest that comes back starts anew. While a request waits or a turn runs, no controller of the guest's device joins
//   the console, the guest device's keyboard and mouse don't act in the holder's profile (guest_kbm_withheld), and while
//   the guest drives, the holder's keyboard and mouse, where they play as the holder's profile, only let go.
// Who may ask (a slot that only watches, of a device with no controller on the console, not released from the web page
// since its last join, not the holder's own device) and who the holder is (the host's pad seated in the profile in front,
// or a controller at the console, which can't pass yet; both at once can't be told apart) the platform finds out; the
// decisions on it are made here.
#pragma once
#include "input/gamepad_map.hpp"
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace prospero {

namespace pass {
using clock = std::chrono::steady_clock;
inline constexpr uint32_t ask_chord = moonlight::dpad_up | moonlight::y;        // Up+Triangle, held: ask
inline constexpr uint32_t give_chord = moonlight::dpad_up | moonlight::x;       // Up+Square: held accepts, a tap takes back
inline constexpr uint32_t decline_chord = moonlight::dpad_down | moonlight::x;  // Down+Square, a tap: decline
// The buttons a chord looks at: any of these pressed beside a chord's own voids it. Triggers and sticks don't.
inline constexpr uint32_t chord_buttons = moonlight::dpad_up | moonlight::dpad_down | moonlight::dpad_left | moonlight::dpad_right |
                                          moonlight::start | moonlight::back | moonlight::left_stick | moonlight::right_stick |
                                          moonlight::left_button | moonlight::right_button | moonlight::home | moonlight::a |
                                          moonlight::b | moonlight::x | moonlight::y | moonlight::touchpad | moonlight::misc;
inline constexpr std::chrono::milliseconds tap_time{500};
inline constexpr std::chrono::seconds ask_hold{2}, accept_hold{3}, answer_time{90}, ask_gap{90};
inline constexpr auto notice_gap = switch_cooldown;  // 20 s, as the console's other "why not" notices

// Whether a press is part of the ask chord alone (Up, Triangle or both, nothing else): the watching notice isn't posted for
// it, so asking doesn't bring "… only watches" up first.
constexpr bool part_of_ask(uint32_t buttons) {
    const uint32_t pressed = buttons & chord_buttons;
    return pressed && !(pressed & ~ask_chord);
}
}  // namespace pass

// One chord of one controller: its taps and holds.
class Chord {
public:
    using clock = pass::clock;
    constexpr explicit Chord(uint32_t bits = 0) : bits_(bits) {}
    // A state its client sent; whether it completed a tap.
    bool update(uint32_t buttons, clock::time_point now) {
        const uint32_t mine = buttons & bits_;
        const bool other = buttons & pass::chord_buttons & ~bits_;
        const bool full = mine == bits_ && !other;
        // A stretch of the chord alone that ends here and didn't count yet: kept for the next look (held), so a hold that
        // reached its time between two looks still counts.
        if (down_ && !full && !used_) ended_ = Stretch{since_, now, presses_};
        if (!mine) {
            const bool tap = pressing_ && clean_ && full_seen_ && now - first_ <= pass::tap_time;
            pressing_ = down_ = full_seen_ = used_ = false;
            return tap;
        }
        if (!pressing_) {
            pressing_ = clean_ = true;
            first_ = now;
            ++presses_;
        }
        if (other) clean_ = false;
        if (full && !down_) since_ = now;
        down_ = full;
        full_seen_ = full_seen_ || full;
        return false;
    }
    // When the press under way began (one of its buttons went down from none), if one is.
    std::optional<clock::time_point> pressed_since() const {
        return pressing_ ? std::optional<clock::time_point>(first_) : std::nullopt;
    }
    // Held, from not_before on, for `hold`: down by now, or in a stretch that ended since the last look. Once per press,
    // until all of its buttons are up. Returns when the hold was complete (its start + hold), which may be before now.
    std::optional<clock::time_point> held_at(clock::time_point now, clock::duration hold, clock::time_point not_before = {}) {
        if (const auto stretch = std::exchange(ended_, std::nullopt);
            stretch && stretch->since >= not_before && stretch->until - stretch->since >= hold) {
            if (pressing_ && stretch->press == presses_) used_ = true;  // the same press, down again since: it counted
            return stretch->since + hold;
        }
        if (!down_ || used_ || since_ < not_before || now - since_ < hold) return std::nullopt;
        used_ = true;
        return since_ + hold;
    }
    bool held(clock::time_point now, clock::duration hold, clock::time_point not_before = {}) {
        return held_at(now, hold, not_before).has_value();
    }
    void clear() { *this = Chord(bits_); }

private:
    uint32_t bits_;
    bool pressing_ = false;   // one of its buttons is down, since first_ (from none of them down)
    bool clean_ = false;      // no other button came during that press
    bool full_seen_ = false;  // all of its buttons were down together in it
    bool down_ = false;       // all of its buttons are down now, and nothing else, since since_
    bool used_ = false;       // its hold counted already in this press
    clock::time_point first_{}, since_{};
    unsigned presses_ = 0;    // counts the presses, to tell whether ended_ was in this one
    struct Stretch {
        clock::time_point since, until;
        unsigned press;
    };
    std::optional<Stretch> ended_;  // the last stretch of the chord alone that ended without counting, until a look
};

// No request, a request waits for the holder's answer, or the guest drives the holder's controller.
enum class PassState : uint8_t { idle, pending, guest };

// What the console's notification says (pass_notice_text).
enum class PassNotice : uint8_t {
    asked,        // the guest asks the holder
    accepted,     // the holder passed the controller
    declined,
    expired,      // nobody answered within answer_time
    taken_back,
    guest_left,   // the guest's stream left: its request or its turn ended
    holder_gone,  // the holder's controller went, its device no longer streams, or it no longer plays as the profile in front
    holder_back,  // the holder's device reconnected (another stream of it took its slot over)
    wait,         // the guest asked again too soon: seconds left
    busy,         // another device's request waits
    passed,       // another device has the controller now
    at_console,   // a controller at the console holds the game: not supported yet
    unknown,      // no stream's controller plays as the profile in front, and the console's controller table can't tell
    nobody,       // no controller to pass
    shared,       // a stream's controller plays as the profile in front, and a controller at the console too: the game may
                  // read either
};

// What the platform does after a call: who drives from now on, and the notice. guest and holder are the slots of the
// request or turn it is about (-1 for none), with their devices (certificates).
struct PassStep {
    // to_guest: the guest drives from now; to_holder: the holder drives again; ended: the turn ended without the holder's
    // controller (it went), so only the guest's side is let go.
    enum class Hand : uint8_t { none, to_guest, to_holder, ended } hand = Hand::none;
    int guest = -1, holder = -1;
    std::string guest_device, holder_device;
    bool turn = false;  // it was about a turn (guest_left, holder_gone), not a request that waited
    std::optional<PassNotice> notice;
    long long seconds = 0;  // wait: how long
};

// A request as the platform finds it, once its ask chord was held (PassControl::asking).
struct PassAsk {
    int slot = -1;
    std::string device;   // the guest's certificate
    bool watches = false; // its slot only watches, its device has no controller on the console, and it wasn't released
                          // from the web page since it last joined
    // none: nobody holds the game; stream: a host's pad; console: a controller at the console; unknown: no host's pad, and the
    // console's controller table couldn't be read for that profile, or wasn't read as its notice was given lately
    // (PassControl::table_quiet); shared: a host's pad, and the console's controller table shows a controller at the console
    // on that profile as well, so which one the game reads can't be told.
    enum class Holder : uint8_t { none, stream, console, unknown, shared } holder_kind = Holder::none;
    int holder = -1;            // stream, shared: the slot of the host's pad seated in the profile in front
    std::string holder_device;  // and its device's certificate
};

// The web page's buttons, through the control socket's PASS.
enum class PassAction : uint8_t { accept, decline, take_back };
// expired: the request's time to answer ran out before the answer came (it ends with that).
enum class PassAnswer : uint8_t { done, nothing_waits, other_guest, not_passed, expired };

inline std::optional<PassAction> parse_pass_action(std::string_view word) {
    if (word == "ACCEPT" || word == "accept") return PassAction::accept;
    if (word == "DECLINE" || word == "decline") return PassAction::decline;
    if (word == "TAKEBACK" || word == "take_back") return PassAction::take_back;
    return std::nullopt;
}

// The control socket's answer to PASS.
inline std::string pass_answer_line(PassAction action, PassAnswer answer) {
    switch (answer) {
    case PassAnswer::done:
        return action == PassAction::accept ? "OK accepted" : action == PassAction::decline ? "OK declined" : "OK taken back";
    case PassAnswer::nothing_waits: return "ERR no request for the controller is waiting";
    case PassAnswer::other_guest:
        return action == PassAction::take_back ? "ERR another device has the controller"
                                               : "ERR another device's request is the one waiting";
    case PassAnswer::not_passed: return "ERR the controller isn't passed";
    case PassAnswer::expired: return "ERR the request for the controller expired";
    }
    return "ERR";
}

template <std::size_t N>
class PassControl {
public:
    using clock = pass::clock;
    using Hand = PassStep::Hand;

    // A state the client of slot nr sent (only those, not Sunshine's own). The holder's taps decline a request or take
    // the controller back.
    PassStep state(std::size_t nr, uint32_t buttons, clock::time_point now) {
        if (nr >= N) return {};
        Chords &chords = chords_[nr];
        const auto give_began = chords.give.pressed_since(), decline_began = chords.decline.pressed_since();
        const bool give_tap = chords.give.update(buttons, now) && give_began && *give_began >= turned_;
        const bool decline_tap = chords.decline.update(buttons, now) && decline_began && *decline_began >= since_;
        chords.ask.update(buttons, now);
        // The accept hold complete by the deadline, or the deadline gone: before any tap (a decline after it is too late).
        if (auto step = settle(now)) return *step;
        if (static_cast<int>(nr) != holder_) return {};
        if (state_ == PassState::guest && give_tap) return end(Hand::to_holder, PassNotice::taken_back);
        if (state_ == PassState::pending && decline_tap) return end(Hand::none, PassNotice::declined);
        return {};
    }

    // The slots whose ask chord has been held for ask_hold by now, each once per hold. The platform finds out about each
    // (PassAsk) and calls ask.
    std::vector<int> asking(clock::time_point now) {
        std::vector<int> slots;
        for (std::size_t nr = 0; nr < N; ++nr)
            if (chords_[nr].ask.held(now, pass::ask_hold)) slots.push_back(static_cast<int>(nr));
        return slots;
    }

    PassStep ask(const PassAsk &asked, clock::time_point now) {
        // A player's Up+Triangle in a game, a controller of the holder's own device, one released from the web page: nothing.
        if (asked.slot < 0 || asked.slot >= static_cast<int>(N) || !asked.watches || asked.device.empty()) return {};
        if (guest_device_is(asked.device)) return {};  // its own request waits, or it drives (from any of its slots)
        if (asked.holder_kind == PassAsk::Holder::console) return once(console_told_, now, PassNotice::at_console);
        if (asked.holder_kind == PassAsk::Holder::unknown) return once(console_told_, now, PassNotice::unknown);
        // Refused as case B is, with no cooldown: nothing was asked.
        if (asked.holder_kind == PassAsk::Holder::shared) {
            PassStep step = once(console_told_, now, PassNotice::shared);
            if (step.notice) {
                step.holder = asked.holder;
                step.holder_device = asked.holder_device;
            }
            return step;
        }
        if (asked.holder_kind == PassAsk::Holder::none || asked.holder < 0 || asked.holder >= static_cast<int>(N))
            return once(nobody_told_, now, PassNotice::nobody);
        if (asked.holder_device == asked.device || asked.holder == asked.slot) return {};
        Guest &guest = guests_[asked.device];
        if (state_ != PassState::idle) {
            if (guest.busy_told && now - *guest.busy_told < pass::notice_gap) return {};
            guest.busy_told = now;
            return note(state_ == PassState::pending ? PassNotice::busy : PassNotice::passed);
        }
        if (guest.asked && now - *guest.asked < pass::ask_gap) {
            if (guest.wait_told) return {};
            guest.wait_told = true;
            PassStep step = note(PassNotice::wait);
            step.seconds = std::chrono::ceil<std::chrono::seconds>(*guest.asked + pass::ask_gap - now).count();
            return step;
        }
        guest.asked = now;
        guest.wait_told = false;
        state_ = PassState::pending;
        guest_ = asked.slot;
        holder_ = asked.holder;
        guest_device_ = asked.device;
        holder_device_ = asked.holder_device;
        since_ = now;
        return about(Hand::none, PassNotice::asked);
    }

    // The clock: the holder's accept hold, and a request nobody answered.
    PassStep tick(clock::time_point now) {
        if (auto step = settle(now)) return *step;
        return {};
    }

    // The web page's Accept, Decline and Take back, for the request or turn of this device (its certificate).
    PassStep answer(PassAction action, const std::string &device, PassAnswer &result, clock::time_point now) {
        // What the clock decided first: the holder's hold accepted already, or the request expired. An answer for another
        // device's request says so, as it would have without the clock.
        const bool theirs = !device.empty() && device == guest_device_;
        if (auto step = settle(now)) {
            result = action == PassAction::take_back        ? PassAnswer::not_passed
                     : !theirs                              ? PassAnswer::other_guest
                     : *step->notice == PassNotice::expired ? PassAnswer::expired
                     : action == PassAction::accept         ? PassAnswer::done
                                                            : PassAnswer::nothing_waits;
            return *step;
        }
        const PassState wanted = action == PassAction::take_back ? PassState::guest : PassState::pending;
        if (state_ != wanted) {
            result = action == PassAction::take_back ? PassAnswer::not_passed : PassAnswer::nothing_waits;
            return {};
        }
        if (device.empty() || device != guest_device_) {
            result = PassAnswer::other_guest;
            return {};
        }
        result = PassAnswer::done;
        if (action == PassAction::accept) {
            state_ = PassState::guest;
            turned_ = now;
            return about(Hand::to_guest, PassNotice::accepted);
        }
        return action == PassAction::decline ? end(Hand::none, PassNotice::declined) : end(Hand::to_holder, PassNotice::taken_back);
    }

    // Slot nr's controller went from the console (it left, was taken off from the web page, or moved to another profile),
    // or no longer plays as the profile in front: a request or turn it holds for ends.
    PassStep pad_gone(std::size_t nr) {
        if (state_ == PassState::idle || static_cast<int>(nr) != holder_) return {};
        return end(state_ == PassState::guest ? Hand::ended : Hand::none, PassNotice::holder_gone);
    }

    // Slot nr went (its stream left, or another stream of its device took it over: reconnect): its chords start anew, and a
    // request or turn of it ends. The guest's leaving gives the holder its controller back; the holder's leaving takes it
    // away. The holder's device reconnecting gives its controller back to it, if it stays, and says so.
    PassStep slot_gone(std::size_t nr, bool reconnect = false) {
        if (nr >= N) return {};
        chords_[nr] = Chords{};
        if (state_ == PassState::idle) return {};
        if (static_cast<int>(nr) == holder_ && reconnect)
            return end(state_ == PassState::guest ? Hand::to_holder : Hand::none, PassNotice::holder_back);
        if (static_cast<int>(nr) == holder_) return pad_gone(nr);
        if (static_cast<int>(nr) != guest_) return {};
        return end(state_ == PassState::guest ? Hand::to_holder : Hand::none, PassNotice::guest_left);
    }

    PassState current() const { return state_; }
    int guest() const { return state_ == PassState::idle ? -1 : guest_; }
    int holder() const { return state_ == PassState::idle ? -1 : holder_; }
    const std::string &guest_device() const { return guest_device_; }
    const std::string &holder_device() const { return holder_device_; }
    // Slot nr's client drives the holder's controller.
    bool drives(std::size_t nr) const { return state_ == PassState::guest && static_cast<int>(nr) == guest_; }
    // Slot nr is the holder's while the guest drives: its input goes to the chords only.
    bool withheld(std::size_t nr) const { return state_ == PassState::guest && static_cast<int>(nr) == holder_; }
    // Slot nr's request waits: its own controller doesn't try to join meanwhile.
    bool waits(std::size_t nr) const { return state_ == PassState::pending && static_cast<int>(nr) == guest_; }
    // Whether the device with this certificate may ask again as far as its own wait goes (ask_gap from its last request):
    // the watching notice names the ask combo only then, as an ask meanwhile only gets "Wait N s".
    bool may_ask_again(const std::string &device, clock::time_point now) const {
        const auto found = guests_.find(device);
        return found == guests_.end() || !found->second.asked || now - *found->second.asked >= pass::ask_gap;
    }
    // The device with this certificate asked for the controller, and its request waits or it drives.
    bool guest_device_is(const std::string &device) const {
        return state_ != PassState::idle && !device.empty() && device == guest_device_;
    }
    // Slot nr's input (of the device with this certificate) goes neither to a controller of its own nor to the holder's:
    // the holder's while the guest drives (to the chords only), and any slot of the guest's device but the one driving,
    // so that none of them joins the console while its request waits or its turn runs.
    bool stays_out(std::size_t nr, const std::string &device) const {
        return withheld(nr) || (guest_device_is(device) && !drives(nr));
    }
    // Whether a key or mouse button of the device with this certificate stays out of the game: while the guest drives, the
    // holder's device's keyboard and mouse where they go with the holder's controller. with: the device's controller its
    // keyboard and mouse go with (its first seated one), -1 for none seated. A release always goes on, so nothing stays
    // held.
    bool kbm_withheld(const std::string &device, int with, bool release) const {
        return !release && state_ == PassState::guest && !device.empty() && device == holder_device_ &&
               (with < 0 || with == holder_);
    }
    // Whether a key or mouse button of the device with this certificate stays out of the game as the guest's: while its
    // request waits or it drives, its own keyboard and mouse don't act in the holder's profile (holder_profile, the one in
    // front when it asked), nor through the shared ones, which play as whoever the console gives them to. user: the profile
    // they would go to (0 for none); shared: they would go to the shared ones. Elsewhere (a profile of its own) they go on.
    // A release always goes on, so nothing stays held.
    bool guest_kbm_withheld(const std::string &device, uint32_t user, bool shared, uint32_t holder_profile, bool release) const {
        if (release || !guest_device_is(device)) return false;
        return shared || (user && user == holder_profile);
    }
    // A notice from the console's controller table (at_console, unknown) was given within notice_gap: the table needn't be
    // read for another, as it would bring none.
    bool table_quiet(clock::time_point now) const { return console_told_ && now - *console_told_ < pass::notice_gap; }
    // Where what the console wants from slot nr's controller (motors, light bar, trigger effects) goes: to whoever drives it.
    std::size_t feedback_slot(std::size_t nr) const { return withheld(nr) ? static_cast<std::size_t>(guest_) : nr; }
    // Whole seconds left to answer the request, rounded up; -1 without one (0 at and after the deadline until the clock
    // ends it).
    long long seconds_left(clock::time_point now) const {
        if (state_ != PassState::pending) return -1;
        const auto left = since_ + pass::answer_time - now;
        return left <= clock::duration::zero() ? 0 : std::chrono::ceil<std::chrono::seconds>(left).count();
    }

private:
    struct Chords {
        Chord ask{pass::ask_chord}, give{pass::give_chord}, decline{pass::decline_chord};
    };
    struct Guest {
        std::optional<clock::time_point> asked, busy_told;
        bool wait_told = false;
    };

    // A request's end by the clock: the holder's accept hold complete at or before the deadline accepts, also when the
    // poll looks only after it (its buttons may be up by then); past the deadline the request expired. The deadline
    // itself belongs to the request.
    std::optional<PassStep> settle(clock::time_point now) {
        if (state_ != PassState::pending) return std::nullopt;
        const auto deadline = since_ + pass::answer_time;
        if (const auto done = chords_[holder_].give.held_at(now, pass::accept_hold, since_); done && *done <= deadline) {
            state_ = PassState::guest;
            turned_ = now;
            return about(Hand::to_guest, PassNotice::accepted);
        }
        if (now > deadline) return end(Hand::none, PassNotice::expired);
        return std::nullopt;
    }

    static PassStep note(PassNotice notice) {
        PassStep step;
        step.notice = notice;
        return step;
    }
    static PassStep once(std::optional<clock::time_point> &told, clock::time_point now, PassNotice notice) {
        if (told && now - *told < pass::notice_gap) return {};
        told = now;
        return note(notice);
    }
    PassStep about(Hand hand, PassNotice notice) const {
        PassStep step;
        step.hand = hand;
        step.guest = guest_;
        step.holder = holder_;
        step.guest_device = guest_device_;
        step.holder_device = holder_device_;
        step.turn = state_ == PassState::guest;
        step.notice = notice;
        return step;
    }
    PassStep end(Hand hand, PassNotice notice) {
        PassStep step = about(hand, notice);
        state_ = PassState::idle;
        guest_ = holder_ = -1;
        guest_device_.clear();
        holder_device_.clear();
        return step;
    }

    std::array<Chords, N> chords_{};
    std::map<std::string, Guest> guests_;  // by certificate, for the host process's life (a few per paired device)
    std::optional<clock::time_point> console_told_, nobody_told_;
    PassState state_ = PassState::idle;
    int guest_ = -1, holder_ = -1;
    std::string guest_device_, holder_device_;
    clock::time_point since_{};  // when the request came
    clock::time_point turned_{};  // when the turn began
};

// Who may ask (the platform's facts on slot nr): its slot only watches (waiting, its device has no profile for it now), it
// wasn't taken off the console from the web page since it last joined, its device has no controller on the console, and
// the host knows the device. Whether the holder is its own device is PassControl::ask's to decide.
constexpr bool may_ask(bool waiting, bool watching, bool released_since_join, bool device_has_pad, bool device_known) {
    return waiting && watching && !released_since_join && !device_has_pad && device_known;
}

// The net under a request or turn, once a second: whether the holder still holds the game. pad: its controller is on the
// console; streams: its device still streams (still_streams); front: the profile in front, 0 when the console didn't say;
// plays_as: the profile its controller plays as (the console's word, else where the host seated it), 0 when unknown;
// nobody: the console said it gives the controller to nobody (plays_as is 0 then).
enum class HolderCheck : uint8_t { holds, pad_gone, left, other_front, nobody };
constexpr HolderCheck holder_check(bool pad, bool streams, uint32_t front, uint32_t plays_as, bool nobody = false) {
    if (!pad) return HolderCheck::pad_gone;
    // Another profile in front ends it at once; a stream that ended, or a controller the console gives to nobody, counts
    // only at the next look (the platform's list is up to a second old; one look at the bus right after a seat or around
    // rest mode may find nobody), so it doesn't hide that.
    if (front && plays_as && front != plays_as) return HolderCheck::other_front;
    if (front && nobody) return HolderCheck::nobody;
    if (!streams) return HolderCheck::left;  // its stream ended and its controller was kept on the console
    return HolderCheck::holds;
}

// Whether the device with this certificate streams, by the running streams' certificates (known: the list was read). A pad
// of a device the host doesn't know, or one looked at before the list was read, counts as streaming, as in SEATS.
inline bool still_streams(const std::vector<std::string> &streaming, bool known, const std::string &device) {
    if (device.empty() || !known) return true;
    for (const auto &cert : streaming)
        if (cert == device) return true;
    return false;
}

// What of the guest's buttons goes into the holder's controller: never PS or Create (Sunshine's held Select, Windows+Esc
// and the keyboard pad's F1 and F2 are PS and Create by then), whatever ps_button_all_players or the console's menus say.
constexpr uint32_t guest_buttons(uint32_t pressed) { return pressed & ~(moonlight::home | moonlight::back); }

// A stick within this of its centre, either way, counts as let go at a handover (handover_holds). A worn stick at rest
// reports a few percent of its range (a resting DualSense's 8-bit axis wanders by 1 to 3 steps of 128, Moonlight passes the
// raw value); 10 % (13 of the console's 128 steps) sits above that and below the dead zone most games apply (15 to 25 %),
// so a stick that rests never keeps the gate shut, and one that rests there can't move the game either. A stick pushed
// further is held: the console would get it.
inline constexpr int stick_drift = 3277;

// Whether a client's state holds something the console would get, as a handover's gate counts it: any button, a trigger
// at trigger_threshold or more (where L2 or R2 counts as pressed), a stick beyond stick_drift. A trigger below that counts
// as let go: a worn trigger at rest can report a few steps above 0 for good, and the gate would stay shut for the whole
// turn; the console then gets only an analog value that small, no press, and games' trigger dead zones swallow it. Stricter
// than wakes_pad on the sticks, which decides only whether a controller joins.
constexpr bool handover_holds(uint32_t flags, uint8_t lt, uint8_t rt, int16_t ls_x, int16_t ls_y, int16_t rs_x, int16_t rs_y) {
    const auto off = [](int16_t v) { return v > stick_drift || v < -stick_drift; };
    return flags || lt >= trigger_threshold || rt >= trigger_threshold || off(ls_x) || off(ls_y) || off(rs_x) || off(rs_y);
}

// The one who gets the controller at a handover: what its client holds then stays out of the game until it lets go. The
// gate is armed only when its client's last state held something (handover_holds), as an idle controller sends nothing
// until its next press, which must go through; used: this state holds something by the same rule. Whether this state
// goes on; real: its client sent it (not Sunshine, nor the keyboard's PS on top of the last state).
inline bool neutral_gate(bool &waits_for_neutral, bool used, bool real) {
    if (waits_for_neutral && real && !used) waits_for_neutral = false;
    return !waits_for_neutral;
}

// The notice for a step, with the guest's name (its device's) and the holder's (the profile its controller plays as).
inline std::string pass_notice_text(const PassStep &step, const std::string &guest, const std::string &holder) {
    if (!step.notice) return {};
    switch (*step.notice) {
    case PassNotice::asked:
        return guest + " asks for the controller. " + holder + ": hold Up+Square 3 s to accept, tap Down+Square to decline";
    case PassNotice::accepted: return holder + " passed the controller to " + guest + ". Tap Up+Square to take it back";
    case PassNotice::declined: return holder + " declined " + guest + "'s request for the controller";
    case PassNotice::expired: return guest + "'s request for the controller expired";
    case PassNotice::taken_back: return holder + " took the controller back from " + guest;
    case PassNotice::guest_left:
        return step.turn ? guest + " left. " + holder + " has the controller again"
                         : guest + " left. Its request for the controller ended";
    case PassNotice::holder_gone:
        return holder + "'s controller no longer plays. " + guest + (step.turn ? "'s turn ended" : "'s request ended");
    case PassNotice::holder_back: return holder + " reconnected. " + guest + (step.turn ? "'s turn ended" : "'s request ended");
    case PassNotice::wait: return "Wait " + std::to_string(step.seconds) + " s to ask for the controller again";
    case PassNotice::busy: return "A request for the controller is already waiting";
    case PassNotice::passed: return "The controller is passed already. Ask again once it is back";
    case PassNotice::at_console: return "Passing the controller from a controller at the console isn't supported yet";
    case PassNotice::unknown:
        return "Can't tell whose controller the game reads: no stream's controller plays as the profile in front";
    case PassNotice::nobody: return "There is no controller to pass: no game in front plays on a stream's controller";
    case PassNotice::shared:
        return "Can't tell whose controller the game reads: a controller at the console plays as " + holder + " too";
    }
    return {};
}

// Said to a device that only watches, beside why, while it could ask: the holder's name.
inline std::string pass_hint(const std::string &holder) { return "To ask " + holder + " for the controller, hold Up+Triangle 2 s"; }

// Said to the guest when its input waits as no game is in front.
inline std::string pass_waits_text(const std::string &guest) { return guest + "'s input waits until a game is in front"; }

}  // namespace prospero
