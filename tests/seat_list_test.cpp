// SPDX-License-Identifier: GPL-3.0-only
#include "control/seat_list.hpp"
#include "web/web_lines.hpp"
#include <cassert>
using namespace prospero;

int main() {
    // The host's own controller of a device that can choose freely: the console gave it to its user, the host seated nothing.
    PadFacts host;
    host.nr = 0;
    host.uuid = "UUID-A";
    host.host = true;
    host.menu_buttons = true;
    host.bus_known = true;
    host.bus_owner = 0x1b1d9381;
    host.idle_s = 7;
    assert(plays_as(host) == 0x1b1d9381);
    assert(pad_problem(host).empty());
    assert(pad_line(host) ==
           "pad nr=0 uuid=UUID-A state=on role=host seat=- bus=1b1d9381 as=1b1d9381 idle=7 streaming=1 waits=0 menu_buttons=1 problem=-");

    // Seated by the host, and the bus agrees.
    PadFacts seated;
    seated.nr = 1;
    seated.uuid = "UUID-B";
    seated.seat = seated.bus_owner = 0x1b1d9382;
    seated.bus_known = true;
    seated.input_waits = true;
    assert(plays_as(seated) == 0x1b1d9382);
    assert(pad_problem(seated).empty());
    assert(pad_line(seated) ==
           "pad nr=1 uuid=UUID-B state=on role=guest seat=1b1d9382 bus=1b1d9382 as=1b1d9382 idle=- streaming=1 waits=1 menu_buttons=0 problem=-");

    // While the bus doesn't say, the host's seat is the best there is.
    seated.bus_known = false;
    assert(plays_as(seated) == 0x1b1d9382);
    assert(pad_problem(seated).empty());
    assert(pad_line(seated).find(" bus=- as=1b1d9382 ") != std::string::npos);

    // The console took the profile away: the controller plays as nobody.
    seated.bus_known = true;
    seated.bus_owner = 0;
    assert(plays_as(seated) == 0);
    assert(pad_problem(seated) == "unseated");
    assert(pad_line(seated).find(" bus=none as=- ") != std::string::npos);
    assert(pad_line(seated).ends_with(" problem=unseated"));
    // Or gave the controller to another profile.
    seated.bus_owner = 0x1b1d9381;
    assert(plays_as(seated) == 0x1b1d9381);
    assert(pad_problem(seated) == "moved");

    // A controller of the console's question that nobody answered yet is no problem.
    PadFacts asked;
    asked.bus_known = true;
    assert(plays_as(asked) == 0);
    assert(pad_problem(asked).empty());

    // A controller left on the console after its device's stream ended: that comes first, whatever else holds.
    seated.streaming = false;
    assert(pad_problem(seated) == "kept");
    assert(pad_line(seated).find(" streaming=0 ") != std::string::npos);
    host.streaming = false;
    assert(pad_problem(host) == "kept");

    // A slot without a controller on the console plays as nobody and has no problem, whatever it remembers.
    for (const auto state : {PadFacts::State::announced, PadFacts::State::watching, PadFacts::State::released}) {
        PadFacts slot = seated;
        slot.state = state;
        assert(plays_as(slot) == 0);
        assert(pad_problem(slot).empty());
    }
    PadFacts released;
    released.nr = 15;
    released.state = PadFacts::State::released;
    released.menu_buttons = true;
    assert(pad_line(released) ==
           "pad nr=15 uuid=- state=released role=guest seat=- bus=- as=- idle=- streaming=1 waits=0 menu_buttons=0 problem=-");
    released.state = PadFacts::State::announced;
    assert(pad_line(released).find(" state=announced ") != std::string::npos);
    released.state = PadFacts::State::watching;
    assert(pad_line(released).find(" state=watching ") != std::string::npos);
    // A uuid stays one word.
    released.uuid = "two words";
    assert(pad_line(released).find(" uuid=- ") != std::string::npos);

    ProfileFacts profile;
    profile.id = 0x1b1d9381;
    assert(profile_line(profile) == "profile id=1b1d9381 signed_in=- front=0 host=- sign_out_in=- controllers=-");
    profile.signed_in = 1;
    profile.front = true;
    profile.host = ProfileFacts::Host::kept;
    assert(profile_line(profile) == "profile id=1b1d9381 signed_in=1 front=1 host=kept sign_out_in=- controllers=-");
    profile.signed_in = 0;
    profile.front = false;
    profile.host = ProfileFacts::Host::signed_in;
    profile.sign_out_in = 31;
    profile.controllers = 0;
    assert(profile_line(profile) == "profile id=1b1d9381 signed_in=0 front=0 host=signed sign_out_in=31 controllers=0");
    profile.controllers = 2;
    assert(profile_line(profile).ends_with(" sign_out_in=31 controllers=2"));

    // Held for another device only while signed (its grace), for another or no known device; a kept one is nobody's.
    {
        ProfileFacts held;
        held.signed_in = 1;
        held.host = ProfileFacts::Host::signed_in;
        held.host_for = "UUID-A";
        assert(!held_for_other_device(held, "UUID-A") && held_for_other_device(held, "UUID-B"));
        assert(held_for_other_device(held, ""));
        held.host_for.clear();  // held for a device the host doesn't know
        assert(held_for_other_device(held, "UUID-A"));
        held.host = ProfileFacts::Host::kept;
        assert(!held_for_other_device(held, "UUID-A") && !held_for_other_device(held, "UUID-B"));
        held.host = ProfileFacts::Host::none;
        assert(!held_for_other_device(held, "UUID-B"));
    }

    // A card's "Spectator only" (card_busy) goes as its first controller's join_block.
    {
        ProfileFacts card;
        card.signed_in = 1;  // signed in at the console, not by the host
        // The controller table can't be read: in use, as before.
        assert(card_busy(card, "UUID-A", false));
        // It can: a controller at the console on it makes it in use, none leaves it free.
        card.controllers = 1;
        assert(card_busy(card, "UUID-A", false));
        card.controllers = 0;
        assert(!card_busy(card, "UUID-A", false));
        // Another device's controller of the host plays as it.
        assert(card_busy(card, "UUID-A", true));
        // Held for another device in its grace: in use for this one, free for that one.
        card.host = ProfileFacts::Host::signed_in;
        card.host_for = "UUID-B";
        assert(card_busy(card, "UUID-A", false) && !card_busy(card, "UUID-B", false));
        // Kept: nobody's, free while no controller at the console is on it.
        card.host = ProfileFacts::Host::kept;
        card.host_for.clear();
        assert(!card_busy(card, "UUID-A", false));
        card.controllers = 1;
        assert(card_busy(card, "UUID-A", false));
        // Not signed in: free; the console didn't say: in use.
        ProfileFacts off;
        off.signed_in = 0;
        assert(!card_busy(off, "UUID-A", false));
        off.controllers = 0;
        assert(!card_busy(off, "UUID-A", false));
        off.signed_in = -1;
        assert(card_busy(off, "UUID-A", false));
    }

    assert(seats_answer({}) == "END");
    const std::string answer = seats_answer({{host, seated}, {profile}, std::nullopt});
    assert(answer == "OK " + pad_line(host) + "\nOK " + pad_line(seated) + "\nOK " + profile_line(profile) + "\nEND");

    // Passing the controller: one line after the profiles while the platform tells (it always does).
    {
        PassFacts pass;
        assert(pass_line(pass) == "pass state=idle guest=- holder=- as=- left=- waits=0");
        pass.guest = "UUID-B";  // left over from what ended: not shown
        pass.left_s = 12;
        pass.as = 0x1b1d9381;
        assert(pass_line(pass) == "pass state=idle guest=- holder=- as=- left=- waits=0");
        pass = {PassState::pending, "UUID-B", "UUID-A", 63, false, 0x1b1d9381};
        assert(pass_line(pass) == "pass state=pending guest=UUID-B holder=UUID-A as=1b1d9381 left=63 waits=0");
        pass = {PassState::guest, "UUID-B", "", 63};
        assert(pass_line(pass) == "pass state=guest guest=UUID-B holder=- as=- left=- waits=0");  // as unknown
        pass.waits = true;  // the guest's input waits for a game in front
        pass.as = 0x2a;
        assert(pass_line(pass) == "pass state=guest guest=UUID-B holder=- as=0000002a left=- waits=1");
        pass = {PassState::pending, "UUID-B", "UUID-A", 63, true};  // only a driving guest's input waits
        assert(pass_line(pass) == "pass state=pending guest=UUID-B holder=UUID-A as=- left=63 waits=0");
        pass = {PassState::pending, "has space", "UUID-A", -1};
        assert(pass_line(pass) == "pass state=pending guest=- holder=UUID-A as=- left=- waits=0");
        SeatFacts facts{{host}, {profile}, PassFacts{PassState::pending, "UUID-B", "UUID-A", 9, false, 0x1b1d9381}};
        const std::string with_pass = seats_answer(facts);
        assert(with_pass == "OK " + pad_line(host) + "\nOK " + profile_line(profile) +
                                "\nOK pass state=pending guest=UUID-B holder=UUID-A as=1b1d9381 left=9 waits=0\nEND");
        const auto read = web::seats(web::ok_lines(with_pass));
        assert(read.pass && read.pass->at("state") == "pending" && read.pass->at("guest") == "UUID-B");
        assert(read.pass->at("holder") == "UUID-A" && read.pass->at("left") == "9");
        // The holder's pad plays as the pass line's profile (pad_line's as), which is how the page finds the one passed.
        assert(read.pass->at("as") == "1b1d9381" && read.pads[0].at("as") == "1b1d9381");
        assert(read.pads.size() == 1 && read.profiles.size() == 1);
    }

    // As the web page reads it (web_lines.hpp).
    const auto seats = web::seats(web::ok_lines(answer));
    assert(!seats.pass);
    assert(seats.pads.size() == 2 && seats.profiles.size() == 1);
    assert(seats.pads[0].at("nr") == "0" && seats.pads[0].at("uuid") == "UUID-A" && seats.pads[0].at("as") == "1b1d9381");
    assert(seats.pads[0].at("problem") == "kept" && seats.pads[0].at("role") == "host");
    assert(seats.pads[0].at("menu_buttons") == "1" && seats.pads[1].at("menu_buttons") == "0");
    assert(seats.pads[1].at("seat") == "1b1d9382" && seats.pads[1].at("bus") == "1b1d9381" && seats.pads[1].at("waits") == "1");
    assert(seats.profiles[0].at("id") == "1b1d9381" && seats.profiles[0].at("host") == "signed" && seats.profiles[0].at("sign_out_in") == "31");
    assert(seats.profiles[0].at("controllers") == "2");
    // A line of neither kind is left out.
    assert(web::seats({"something else", "pad", "profile"}).pads.empty());
    assert(web::seats({"something else", "pad", "profile"}).profiles.empty());
    return 0;
}
