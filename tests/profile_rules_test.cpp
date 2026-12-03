// SPDX-License-Identifier: GPL-3.0-only
#include "input/profile_rules.hpp"
#include <cassert>
#include <chrono>
#include <optional>
#include <string>
#include <vector>
using namespace prospero;

int main() {
    // Joining: a profile one of the host's controllers holds, of any device, is taken.
    assert(join_block({true, Answer::no, false}) == JoinBlock::held);
    assert(join_block({true, Answer::yes, true}) == JoinBlock::held);
    // Not signed in: the host signs it in.
    assert(join_block({false, Answer::no, false}) == JoinBlock::none);
    // Signed in by the host for a controller that left: free again.
    assert(join_block({false, Answer::yes, true}) == JoinBlock::none);
    // Signed in by someone else: a controller in the room may play as it.
    assert(join_block({false, Answer::yes, false}) == JoinBlock::signed_in_elsewhere);
    // The console didn't say.
    assert(join_block({false, Answer::unknown, false}) == JoinBlock::unknown);
    assert(join_block({false, Answer::unknown, true}) == JoinBlock::unknown);
    // Signed in by the host for another device (kept in front, or in its grace): that device's to come back to. Its card
    // counts it as in use; a device with the profile in its list joins it as before.
    assert(join_block({false, Answer::yes, true, true}, true) == JoinBlock::signed_in_elsewhere);
    assert(join_block({false, Answer::yes, true, true}) == JoinBlock::none);
    assert(join_block({false, Answer::yes, true, false}, true) == JoinBlock::none);
    // Not signed in any more, or held: as without a card.
    assert(join_block({false, Answer::no, false, true}, true) == JoinBlock::none);
    assert(join_block({true, Answer::yes, true, false}, true) == JoinBlock::held);
    assert(join_block({false, Answer::yes, false, false}, true) == JoinBlock::signed_in_elsewhere);
    assert(join_block({false, Answer::unknown, true, true}, true) == JoinBlock::unknown);

    const auto set = *parse_profiles("1b1d9381,1b1d9382,1b1d9383");
    assert((join_order(set, 0) == std::vector<uint32_t>{0x1b1d9381, 0x1b1d9382, 0x1b1d9383}));
    assert((join_order(set, 0x1b1d9382) == std::vector<uint32_t>{0x1b1d9382, 0x1b1d9381, 0x1b1d9383}));
    // A last profile the device no longer has doesn't come first.
    assert((join_order(set, 0x1b1d9389) == std::vector<uint32_t>{0x1b1d9381, 0x1b1d9382, 0x1b1d9383}));
    assert(join_order(*parse_profiles("none"), 0x1b1d9381).empty());

    // A profile picked in Moonlight: the stream's first controller plays as it or not at all, for a device with a list
    // and for one that can choose freely or isn't set yet, whether it holds the host's role or not.
    using Kind = JoinPlan::Kind;
    const auto free = parse_profiles("free");
    for (const auto &any : {free, std::optional<ProfileSet>()}) {
        for (const bool host : {true, false}) {
            const auto first = join_plan(any, 0x1b1d9389, false, 0, 0, host);
            assert(first.kind == Kind::card && (first.order == std::vector<uint32_t>{0x1b1d9389}));
            // A further controller of such a device has no profile: the card named one, and nobody is asked. It watches.
            const auto second = join_plan(any, 0x1b1d9389, true, 0x1b1d9381, 0, host);
            assert(second.kind == Kind::watch && second.order.empty());
        }
        // Without a card (a game, or the plain "PS5 Screen"): the host's controller plays as the console's user, as
        // before cards, whatever profile it last switched to; every other one only watches, where the console asked
        // before.
        assert(join_plan(any, 0, false, 0, 0, true).kind == Kind::console_user);
        assert(join_plan(any, 0, false, 0x1b1d9381, 0, true).kind == Kind::console_user);
        assert(join_plan(any, 0, false, 0, 0, false).kind == Kind::watch);
        assert(join_plan(any, 0, true, 0, 0, false).kind == Kind::watch);
        // Such a device can't switch: a switched profile from somewhere changes nothing.
        assert(join_plan(any, 0x1b1d9389, false, 0, 0x1b1d9381, true).kind == Kind::card);
        assert(join_plan(any, 0, false, 0, 0x1b1d9381, true).kind == Kind::console_user);
    }
    const auto listed = std::optional<ProfileSet>(set);
    for (const bool host : {true, false}) {
        const auto first = join_plan(listed, 0x1b1d9382, false, 0x1b1d9383, 0, host);
        assert(first.kind == Kind::card && (first.order == std::vector<uint32_t>{0x1b1d9382}));
        // A further controller of a device with a list takes the next of its profiles, where it last switched to first.
        const auto second = join_plan(listed, 0x1b1d9382, true, 0x1b1d9383, 0, host);
        assert(second.kind == Kind::list && (second.order == std::vector<uint32_t>{0x1b1d9383, 0x1b1d9381, 0x1b1d9382}));
        // A game started from the list, or a picked profile the device no longer has: its list, as before. The host's
        // role makes no difference: it never played as the console's user.
        for (const uint32_t picked : {0u, 0x1b1d9389u}) {
            const auto plan = join_plan(listed, picked, false, 0, 0, host);
            assert(plan.kind == Kind::list && (plan.order == std::vector<uint32_t>{0x1b1d9381, 0x1b1d9382, 0x1b1d9383}));
        }
        // Its player switched profile in this stream, and the controller is added again (RELEASEPADS, lost): back where
        // it switched to, then the rest of the list, not the card's profile first.
        const auto back = join_plan(listed, 0x1b1d9381, false, 0, 0x1b1d9383, host);
        assert(back.kind == Kind::list && (back.order == std::vector<uint32_t>{0x1b1d9383, 0x1b1d9381, 0x1b1d9382}));
        // A new stream from the card with nothing switched in it: the card, whatever was switched to in older streams.
        assert(join_plan(listed, 0x1b1d9381, false, 0x1b1d9383, 0, host).kind == Kind::card);
        // Switched to a profile the device no longer has: the card again.
        const auto gone = join_plan(listed, 0x1b1d9381, false, 0, 0x1b1d9389, host);
        assert(gone.kind == Kind::card && (gone.order == std::vector<uint32_t>{0x1b1d9381}));
    }
    // A device that only watches has nothing to pick, whatever its stream names or its role.
    for (const bool host : {true, false}) {
        assert(join_plan(parse_profiles("none"), 0x1b1d9381, false, 0, 0, host).kind == Kind::none);
        assert(join_plan(parse_profiles("guest"), 0x1b1d9381, false, 0, 0, host).kind == Kind::none);
        assert(join_plan(parse_profiles("none"), 0, false, 0, 0x1b1d9381, host).kind == Kind::none);
    }

    // A device's new stream and a controller its last one left on the console (the handover).
    {
        const uint32_t user = 0x1b1d9381, other = 0x1b1d9382;
        for (const auto &any : {free, std::optional<ProfileSet>()}) {
            // The same card again, or a card of the profile it sits in: it stays.
            assert(handover_keeps(any, other, other, user, user));
            assert(handover_keeps(any, user, other, user, user));
            // Another card than the last one and than where it sits: it goes, and a press adds it anew.
            assert(!handover_keeps(any, 0x1b1d9383, other, other, user));
            // From a card to a game or the plain "PS5 Screen": it stays only as the console's user.
            assert(!handover_keeps(any, 0, other, other, user));
            assert(handover_keeps(any, 0, other, user, user));
            assert(handover_keeps(any, 0, 0, user, user));
            // One added without libSceMbus sits in no profile of the host's: it stays.
            assert(handover_keeps(any, 0, 0, 0, user));
            assert(!handover_keeps(any, other, 0, 0, user));
        }
        // A device with a list keeps it in its profile for a game, as before cards.
        assert(handover_keeps(listed, 0, user, 0x1b1d9383, user));
        assert(!handover_keeps(listed, 0x1b1d9383, user, other, user));
        assert(handover_keeps(listed, 0x1b1d9383, user, 0x1b1d9383, user));
    }

    // Seating right after the add: in time, late, or failed; only a late one is tried once more at once.
    {
        using namespace std::chrono_literals;
        assert(seat_verdict(0, 0us) == SeatVerdict::ok);
        assert(seat_verdict(0, 1999us) == SeatVerdict::ok);
        assert(seat_verdict(0, 2ms) == SeatVerdict::late);
        assert(seat_verdict(0, 30ms) == SeatVerdict::late);
        assert(seat_verdict(-1, 0us) == SeatVerdict::failed);
        assert(seat_verdict(static_cast<int>(0x809b0005), 30ms) == SeatVerdict::failed);
        assert(seat_again(SeatVerdict::late) && !seat_again(SeatVerdict::ok) && !seat_again(SeatVerdict::failed));
        static_assert(seat_in_time >= 1ms && seat_in_time <= 5ms);
        // A keyboard or mouse late twice stays off for late_retry_gap, or until its device's controller is seated again.
        LateGuard guard;
        const auto t0 = std::chrono::steady_clock::now();
        assert(guard.may_try(t0));
        guard.late_twice(t0);
        assert(!guard.may_try(t0) && !guard.may_try(t0 + 999ms) && guard.may_try(t0 + late_retry_gap));
        guard.seated_again();
        assert(guard.may_try(t0));
        guard.late_twice(t0);
        guard.late_twice(t0 + 500ms);  // late twice again on its next try: the gap starts anew
        assert(!guard.may_try(t0 + 1200ms) && guard.may_try(t0 + 1500ms));
    }

    // Starting a game while nobody is in front: only a device with profiles of its own starts it for one of them.
    assert(launch_sign_in(set, Answer::no) == LaunchSignIn::yes);
    assert(launch_sign_in(*parse_profiles("1b1d9381,guest"), Answer::no) == LaunchSignIn::yes);
    // Someone is in front: the game starts for them, as before.
    assert(launch_sign_in(set, Answer::yes) == LaunchSignIn::no);
    // Not on a guess.
    assert(launch_sign_in(set, Answer::unknown) == LaunchSignIn::unknown);
    // Free, not set, only watching, or only the Quick Play guest: nothing changes.
    assert(launch_sign_in(*parse_profiles("free"), Answer::no) == LaunchSignIn::no);
    assert(launch_sign_in(std::nullopt, Answer::no) == LaunchSignIn::no);
    assert(launch_sign_in(*parse_profiles("none"), Answer::no) == LaunchSignIn::no);
    assert(launch_sign_in(*parse_profiles("guest"), Answer::no) == LaunchSignIn::no);

    // The welcome screen over that game: X only once the pad has settled, the game runs without the screen and nobody is
    // in front.
    using A = Answer;
    assert(welcome_step({true, A::yes, A::no, A::no}) == WelcomeStep::press);
    assert(welcome_step({false, A::yes, A::no, A::no}) == WelcomeStep::wait);
    assert(welcome_step({true, A::no, A::no, A::no}) == WelcomeStep::wait);
    assert(welcome_step({true, A::unknown, A::no, A::no}) == WelcomeStep::wait);
    assert(welcome_step({true, A::yes, A::unknown, A::no}) == WelcomeStep::wait);
    assert(welcome_step({true, A::yes, A::no, A::unknown}) == WelcomeStep::wait);
    // The game has the screen, or someone is in front: nothing to press.
    assert(welcome_step({true, A::yes, A::yes, A::no}) == WelcomeStep::done);
    assert(welcome_step({false, A::unknown, A::unknown, A::yes}) == WelcomeStep::done);
    static_assert(welcome_window >= std::chrono::seconds(20) && welcome_settle >= std::chrono::milliseconds(500));
    // The greeting: only for a device streaming alone while nobody is in front.
    assert(welcome_greeting(true, A::no));
    assert(!welcome_greeting(true, A::yes));
    assert(!welcome_greeting(true, A::unknown));
    assert(!welcome_greeting(false, A::no));

    // Signing out: never someone else's, nor one a controller of the host sits in.
    assert(sign_out({false, false, Answer::no, Answer::no}) == SignOut::never);
    assert(sign_out({true, true, Answer::no, Answer::no}) == SignOut::never);
    // The profile in front stays signed in, kept for its device (issue 52) and for whoever sits at the TV.
    assert(sign_out({true, false, Answer::yes, Answer::no}) == SignOut::kept);
    assert(sign_out({true, false, Answer::yes, Answer::yes}) == SignOut::kept);
    // Not on a guess: the console didn't say what is in front, or who a controller the console asked about plays as.
    assert(sign_out({true, false, Answer::unknown, Answer::no}) == SignOut::later);
    assert(sign_out({true, false, Answer::no, Answer::unknown}) == SignOut::later);
    // Such a controller plays as it.
    assert(sign_out({true, false, Answer::no, Answer::yes}) == SignOut::later);
    assert(sign_out({true, false, Answer::no, Answer::no}) == SignOut::now);
    // The game the host started for it is still open: it waits, and goes once the game is closed.
    assert(sign_out({true, false, Answer::no, Answer::no, Answer::yes}) == SignOut::later);
    assert(sign_out({true, false, Answer::no, Answer::no, Answer::unknown}) == SignOut::later);
    assert(sign_out({true, false, Answer::no, Answer::no, Answer::no}) == SignOut::now);
    // In front or seated still decides first.
    assert(sign_out({true, false, Answer::yes, Answer::no, Answer::yes}) == SignOut::kept);
    assert(sign_out({true, true, Answer::no, Answer::no, Answer::yes}) == SignOut::never);
    static_assert(sign_out_grace >= std::chrono::seconds(30) && sign_out_grace <= std::chrono::seconds(60));

    // The host's profiles (issue 52): one kept as it was in front can be joined again, but isn't signed out by the host.
    {
        const std::string a = "device-a", b = "device-b";
        HostProfiles host;
        host.add(0x1b1d9381, a);
        host.add(0x1b1d9382, b);
        host.add(0x1b1d9381, a);
        assert((host.signed_in == std::vector<uint32_t>{0x1b1d9381, 0x1b1d9382}));
        assert(host.knows(0x1b1d9381) && host.signed_in_by_host(0x1b1d9381) && !host.knows(0x1b1d9383));
        // Each is held for the device it was signed in for.
        assert(host.device_of(0x1b1d9381) == a && host.device_of(0x1b1d9382) == b && host.device_of(0x1b1d9383).empty());
        assert(!host.for_other_device(0x1b1d9381, a) && host.for_other_device(0x1b1d9381, b));
        assert(!host.for_other_device(0x1b1d9383, a));  // not the host's at all: join_block goes by signed_in
        assert(host.for_other_device(0x1b1d9381, ""));  // a device the host doesn't know isn't the one
        host.keep(0x1b1d9381);
        assert((host.signed_in == std::vector<uint32_t>{0x1b1d9382}));
        assert((host.kept == std::vector<uint32_t>{0x1b1d9381}));
        assert(host.knows(0x1b1d9381) && !host.signed_in_by_host(0x1b1d9381));
        // Its device comes back: free to join, as a profile the host signed in, also from its card.
        assert(join_block({false, Answer::yes, host.knows(0x1b1d9381), host.for_other_device(0x1b1d9381, a)}, true) ==
               JoinBlock::none);
        // Another device's card finds it in use; that device's list may join it, as before cards.
        assert(join_block({false, Answer::yes, host.knows(0x1b1d9381), host.for_other_device(0x1b1d9381, b)}, true) ==
               JoinBlock::signed_in_elsewhere);
        assert(join_block({false, Answer::yes, host.knows(0x1b1d9381), host.for_other_device(0x1b1d9381, b)}) == JoinBlock::none);
        // Keeping one the host didn't sign in, or one already kept, changes nothing.
        host.keep(0x1b1d9383);
        host.keep(0x1b1d9381);
        assert((host.kept == std::vector<uint32_t>{0x1b1d9381}) && !host.knows(0x1b1d9383));
        // A controller sits in it: the host's again, signed out after it leaves, and held for that controller's device.
        host.seat(0x1b1d9381, b);
        assert(host.kept.empty() && host.signed_in_by_host(0x1b1d9381) && host.device_of(0x1b1d9381) == b);
        assert(host.for_other_device(0x1b1d9381, a));
        // One signed in by the host that another device's controller joins (from its list) is that device's now.
        host.seat(0x1b1d9382, a);
        assert(host.device_of(0x1b1d9382) == a);
        // Seating one that isn't the host's changes nothing.
        host.seat(0x1b1d9383, a);
        assert(!host.knows(0x1b1d9383) && host.device_of(0x1b1d9383).empty());
        // Signed out on the console: forgotten, so someone else signing it in later blocks the device again.
        host.keep(0x1b1d9382);
        host.forget(0x1b1d9382);
        assert(!host.knows(0x1b1d9382) && host.device_of(0x1b1d9382).empty());
        assert(join_block({false, Answer::yes, host.knows(0x1b1d9382)}) == JoinBlock::signed_in_elsewhere);
        // Signed in anew by the host while kept: the host's again, for the device it was signed in for now.
        host.keep(0x1b1d9381);
        host.add(0x1b1d9381, a);
        assert(host.kept.empty() && host.signed_in_by_host(0x1b1d9381) && host.device_of(0x1b1d9381) == a);
    }

    // Keyboard and mouse: without a stream behind it, only a release, and only on the shared devices.
    for (const bool fallback : {false, true}) {
        assert(kbm_route(false, false, false, fallback) == KbmRoute::none);
        assert(kbm_route(false, false, true, fallback) == KbmRoute::none);
        assert(kbm_route(false, true, true, fallback) == KbmRoute::shared);
        // A stream's device, whatever its profiles: its own devices while it has a profile for them.
        assert(kbm_route(true, false, true, fallback) == KbmRoute::own);
        assert(kbm_route(true, true, true, fallback) == KbmRoute::own);
    }
    // Without one, nothing, never the shared ones, which the console would ask about; but while libSceMbus isn't up and the
    // device would play as the console's user, the shared ones, as before cards.
    assert(kbm_route(true, false, false) == KbmRoute::none);
    assert(kbm_route(true, true, false) == KbmRoute::none);
    assert(kbm_route(true, false, false, true) == KbmRoute::shared);
    assert(kbm_route(true, true, false, true) == KbmRoute::shared);
    // Where a device's own keyboard and mouse sit while none of its controllers does (keyboard_mouse_pad = 0).
    for (const auto &any : {free, std::optional<ProfileSet>()}) {
        assert(padless_kbm(any, 0x1b1d9381) == PadlessKbm::card);
        assert(padless_kbm(any, 0) == PadlessKbm::console_user);
    }
    assert(padless_kbm(listed, 0x1b1d9381) == PadlessKbm::card);
    assert(padless_kbm(listed, 0x1b1d9389) == PadlessKbm::none);  // a card of a profile the device no longer has
    assert(padless_kbm(listed, 0) == PadlessKbm::none);  // a game of the list: no controller says which one yet
    assert(padless_kbm(parse_profiles("none"), 0x1b1d9381) == PadlessKbm::none);
    assert(padless_kbm(parse_profiles("none"), 0) == PadlessKbm::none);
    // Without libSceMbus, an unbound controller only while the console has exactly one profile signed in.
    assert(unbound_ok(1) && !unbound_ok(0) && !unbound_ok(2) && !unbound_ok(-1));

    // The console's user for a device that can choose freely or isn't set yet, streaming a game or the plain "PS5 Screen":
    // the one profile signed in, the console's first while none is, nobody while more are (the console asked then) or
    // while the system doesn't say.
    assert(console_user_choice(1) == ConsoleUser::one && console_user_choice(0) == ConsoleUser::first);
    assert(console_user_choice(2) == ConsoleUser::several && console_user_choice(-1) == ConsoleUser::unknown);
    assert(console_user_profile({0x22}, 1, 0x11) == 0x22);
    assert(console_user_profile({}, 0, 0x11) == 0x11);
    assert(console_user_profile({0x22, 0x33}, 2, 0x11) == 0);
    assert(console_user_profile({}, -1, 0x11) == 0);
    assert(console_user_profile({}, 1, 0x11) == 0);
    return 0;
}
