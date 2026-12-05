// SPDX-License-Identifier: GPL-3.0-only
// Who plays as which console profile right now, for the web page's Players view and the control socket's SEATS: each
// controller the host has on the console or keeps a slot for, and each profile of the console as the host sees it. The
// platform gathers the facts (input_seats_ps5.cpp, seat_facts); here they become lines, and the two things the page should
// not have to work out itself: which profile a controller plays as, and whether something about it is wrong.
// Portable (tests/seat_list_test.cpp).
#pragma once
#include "control/device_profiles.hpp"
#include "input/pass_control.hpp"
#include "input/profile_rules.hpp"
#include <optional>
#include <string>
#include <vector>

namespace prospero {

// One slot of the host's controllers (Sunshine's gamepad slots, 0 to 15).
struct PadFacts {
    int nr = 0;
    std::string uuid;  // its paired device; empty when the host doesn't know it
    // on: a virtual controller is on the console. announced: its client named it, it is added at its first use.
    // watching: its device has no profile for it now (none, all taken, a controller at the console on it, or signed in on
    // the console by someone else where the console's controller table can't be read).
    // released: taken off the console from the web page, it is added again at its next use.
    enum class State { on, announced, watching, released } state = State::on;
    bool host = false;      // it holds the host's role (pad_roles.hpp)
    uint32_t seat = 0;      // the profile the host seated it in; 0 when the console asked or chose
    bool bus_known = false; // the console's bus said who it gives the controller to
    uint32_t bus_owner = 0; // that profile, 0 for none (the console's question is still open, or the profile was taken away)
    long long idle_s = -1;  // seconds since its client last pressed or moved something; -1 when it never did
    bool streaming = true;  // its device has a running stream; false for a controller kept after its stream ended
    bool input_waits = false;  // no game is in front and its profile doesn't reach the console's menus (menu_access.hpp)
    bool menu_buttons = false;  // the host allows this controller to send PS and Create
};

// One profile of the console.
struct ProfileFacts {
    uint32_t id = 0;
    int signed_in = -1;  // 1, 0, or -1 when the console didn't say
    bool front = false;  // the profile in front on the console
    // signed: the host signed it in and signs it out again once no controller of its own sits in it. kept: the host
    // signed it in and left it signed in because it was in front (profile_rules.hpp, HostProfiles).
    enum class Host { none, signed_in, kept } host = Host::none;
    // The paired device (its uuid) the host holds it for while it is signed (in its grace), signed in for it or played as
    // by it last; empty for a kept one, which the host holds for no device, and when the host holds it for none or for a
    // device it doesn't know (profile_rules.hpp, HostProfiles::for_other_device). Not on the SEATS line.
    std::string host_for;
    long long sign_out_in = -1;  // seconds until the host looks at signing it out; -1 when it isn't about to
    // The controllers on it that aren't the host's (a DualSense in the room, the tools' pad), by the console's controller
    // table (profile_rules.hpp, controllers_at_console); -1 while the table can't be read.
    int controllers = -1;
};

// Passing the controller (input/pass_control.hpp): no request, one waiting for the holder's answer, or a guest driving
// the holder's controller; the two devices by uuid (empty for none or one the host doesn't know), the seconds left to
// answer (-1 when nothing waits), whether the guest's input waits for a game in front (only while it drives), and the
// profile the holder's controller plays as (the one in front when the request came; 0 when unknown): the guest plays as
// it while it drives, and the holder's controller in it is the one passed.
struct PassFacts {
    PassState state = PassState::idle;
    std::string guest, holder;
    long long left_s = -1;
    bool waits = false;
    uint32_t as = 0;
};

struct SeatFacts {
    std::vector<PadFacts> pads;
    std::vector<ProfileFacts> profiles;
    std::optional<PassFacts> pass;  // the platform always tells
};

// Whether the host holds the profile for another device than this one (its uuid), as HostProfiles::for_other_device: only
// one in its grace (signed), held for another or no known device. A kept one is nobody's. A card of this device counts
// one held for another as in use (join_block), so its badge does too.
inline bool held_for_other_device(const ProfileFacts &profile, const std::string &uuid) {
    return profile.host == ProfileFacts::Host::signed_in && (uuid.empty() || profile.host_for != uuid);
}

// Whether a profile's card says "Spectator only" for this device (its uuid): what its first controller would find
// (prospero::join_block for a card, in add_pad). other_device_plays: a controller of another device plays as it
// (plays_as). A controller at the console on it makes it in use; without one, a profile someone signed in at the console
// is free. Where the console's controller table can't be read, one signed in by someone other than the host is in use,
// and while the console doesn't say whether it is signed in, so is every one.
inline bool card_busy(const ProfileFacts &profile, const std::string &uuid, bool other_device_plays) {
    ProfileUse use;
    use.held_by_host = other_device_plays;
    use.signed_in = profile.signed_in < 0 ? Answer::unknown : profile.signed_in ? Answer::yes : Answer::no;
    use.host_signed_in = profile.host != ProfileFacts::Host::none;
    use.for_other_device = held_for_other_device(profile, uuid);
    use.at_console = profile.controllers < 0 ? Answer::unknown : profile.controllers ? Answer::yes : Answer::no;
    return join_block(use, true) != JoinBlock::none;
}

// The profile a controller plays as, 0 when nobody can tell: what the console's bus says, or else where the host seated
// it. Only a controller that is on the console plays.
inline uint32_t plays_as(const PadFacts &pad) {
    if (pad.state != PadFacts::State::on) return 0;
    if (pad.bus_known) return pad.bus_owner;
    return pad.seat;
}

// What is wrong with a controller, "" when nothing is:
//   kept     it is on the console although its device no longer streams. While it is, the profile it plays as has this
//            controller, and where it was measured an app took input from only one of two controllers of a profile
//            (docs/status-archive.md): another one, at the console, may be ignored there.
//   unseated the host seated it in a profile and the console gives it to nobody: the profile was taken away, by another
//            controller answering for it or by someone signing it out. Its input reaches no one.
//   moved    the host seated it in a profile and the console gives it to another one.
inline std::string pad_problem(const PadFacts &pad) {
    if (pad.state != PadFacts::State::on) return {};
    if (!pad.streaming) return "kept";
    if (pad.seat && pad.bus_known && pad.bus_owner == 0) return "unseated";
    if (pad.seat && pad.bus_known && pad.bus_owner != pad.seat) return "moved";
    return {};
}

namespace seat_detail {
inline std::string user(uint32_t id) { return id ? format_user_id(id) : std::string("-"); }
inline std::string seconds(long long value) { return value < 0 ? std::string("-") : std::to_string(value); }
inline std::string word(const std::string &text) {
    return text.empty() || text.find_first_of(" \n\r") != std::string::npos ? std::string("-") : text;
}
}  // namespace seat_detail

// "pad nr=<n> uuid=<uuid|-> state=<on|announced|watching|released> role=<host|guest> seat=<id|-> bus=<id|none|->
//  as=<id|-> idle=<seconds|-> streaming=<0|1> waits=<0|1> menu_buttons=<0|1> problem=<kept|unseated|moved|->": SEATS, after "OK ".
// Profile ids are hex as in USERS; bus is "-" while the console's bus didn't say and "none" when it gives the controller
// to nobody.
inline std::string pad_line(const PadFacts &pad) {
    static constexpr const char *states[] = {"on", "announced", "watching", "released"};
    const std::string problem = pad_problem(pad);
    return "pad nr=" + std::to_string(pad.nr) + " uuid=" + seat_detail::word(pad.uuid) + " state=" +
           states[static_cast<int>(pad.state)] + " role=" + (pad.host ? "host" : "guest") + " seat=" + seat_detail::user(pad.seat) +
           " bus=" + (!pad.bus_known ? std::string("-") : pad.bus_owner ? format_user_id(pad.bus_owner) : std::string("none")) +
           " as=" + seat_detail::user(plays_as(pad)) + " idle=" + seat_detail::seconds(pad.idle_s) + " streaming=" +
           (pad.streaming ? "1" : "0") + " waits=" + (pad.input_waits ? "1" : "0") +
           " menu_buttons=" + (pad.state == PadFacts::State::on && pad.menu_buttons ? "1" : "0") +
           " problem=" + (problem.empty() ? "-" : problem);
}

// "profile id=<id> signed_in=<1|0|-> front=<0|1> host=<signed|kept|-> sign_out_in=<seconds|-> controllers=<n|->": SEATS,
// after "OK ". controllers: those on it that aren't the host's, "-" while the console's controller table can't be read.
inline std::string profile_line(const ProfileFacts &profile) {
    return "profile id=" + format_user_id(profile.id) + " signed_in=" +
           (profile.signed_in < 0 ? "-"
            : profile.signed_in   ? "1"
                                  : "0") +
           " front=" + (profile.front ? "1" : "0") + " host=" +
           (profile.host == ProfileFacts::Host::signed_in ? "signed"
            : profile.host == ProfileFacts::Host::kept    ? "kept"
                                                          : "-") +
           " sign_out_in=" + seat_detail::seconds(profile.sign_out_in) +
           " controllers=" + (profile.controllers < 0 ? std::string("-") : std::to_string(profile.controllers));
}

// "pass state=<idle|pending|guest> guest=<uuid|-> holder=<uuid|-> as=<id|-> left=<seconds|-> waits=<0|1>": SEATS, after
// "OK ". guest, holder and as (the profile the holder's controller plays as, hex as in USERS) while a request waits or a
// turn runs; left while a request waits; waits 1 while the guest drives and its input is held back because no game is in
// front (a media app, the store and the home screen alike).
inline std::string pass_line(const PassFacts &pass) {
    static constexpr const char *states[] = {"idle", "pending", "guest"};
    const bool idle = pass.state == PassState::idle;
    return std::string("pass state=") + states[static_cast<int>(pass.state)] +
           " guest=" + (idle ? std::string("-") : seat_detail::word(pass.guest)) +
           " holder=" + (idle ? std::string("-") : seat_detail::word(pass.holder)) +
           " as=" + seat_detail::user(idle ? 0 : pass.as) +
           " left=" + seat_detail::seconds(pass.state == PassState::pending ? pass.left_s : -1) +
           " waits=" + (pass.state == PassState::guest && pass.waits ? "1" : "0");
}

// The whole answer: the controllers by slot, then the profiles in the order given, then passing the controller, then END.
inline std::string seats_answer(const SeatFacts &facts) {
    std::string out;
    for (const auto &pad : facts.pads) out += "OK " + pad_line(pad) + '\n';
    for (const auto &profile : facts.profiles) out += "OK " + profile_line(profile) + '\n';
    if (facts.pass) out += "OK " + pass_line(*facts.pass) + '\n';
    return out + "END";
}

}  // namespace prospero
