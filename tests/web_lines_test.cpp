// SPDX-License-Identifier: GPL-3.0-only
#include "web/web_lines.hpp"
#include <cassert>
#include <iostream>
using namespace prospero::web;

int main() {
    const auto lines = ok_lines("OK a b\nOK c\nEND\n");
    assert(lines.size() == 2 && lines[0] == "a b" && lines[1] == "c");
    assert(ok_lines("ERR unknown\n").empty());
    assert(ok_lines("OK\n").size() == 1);

    const auto stream = fields("uuid=U1 address=192.168.1.20 codec=HEVC hdr=0 mode=1920x1080@60 kbps=20000 secs=5 pads=1 "
                               "role=capture channel=- name=Living room PC",
                               "name");
    assert(stream.at("uuid") == "U1" && stream.at("codec") == "HEVC" && stream.at("mode") == "1920x1080@60");
    assert(stream.at("name") == "Living room PC");
    assert(fields("", "name").empty());

    const auto st = status("running=1 app=PS5 Screen pending=0 address=192.168.1.20 client=Living room PC");
    assert(st.at("running") == "1" && st.at("app") == "PS5 Screen" && st.at("pending") == "0");
    assert(st.at("address") == "192.168.1.20" && st.at("client") == "Living room PC");
    const auto idle = status("running=0 app= pending=2 address= client=");
    assert(idle.at("app").empty() && idle.at("pending") == "2" && idle.at("client").empty());
    assert(idle.find("lan") == idle.end());  // an older host
    // lan=1: the control socket is open to the LAN (control_lan).
    const auto open = status("running=0 app=PS5 Screen pending=0 lan=1 address= client=");
    assert(open.at("app") == "PS5 Screen" && open.at("pending") == "0" && open.at("lan") == "1");
    assert(open.at("address").empty() && open.at("client").empty());
    // A client name that looks like more keys stays the name.
    const auto named = status("running=1 app=PS5 Screen pending=0 lan=0 address=203.0.113.9 client=Phone lan=1 address=x");
    assert(named.at("lan") == "0" && named.at("address") == "203.0.113.9" && named.at("client") == "Phone lan=1 address=x");

    const auto dev = device("ABC-1 1 1920x1080@60 Steam Deck");
    assert(dev.at("uuid") == "ABC-1" && dev.at("streaming") == "1" && dev.at("mode") == "1920x1080@60");
    assert(dev.at("name") == "Steam Deck");
    assert(device("ABC-2 0 - Phone").at("mode").empty());

    const auto pair = pairing("3 Living room PC 192.168.1.20");
    assert(pair.at("id") == "3" && pair.at("name") == "Living room PC" && pair.at("address") == "192.168.1.20");
    assert(pairing("4 Phone").at("address").empty());

    const auto user = console_user("1b1d9381 Player One");
    assert(user.at("id") == "1b1d9381" && user.at("name") == "Player One");
    assert(console_user("1b1d9382").at("name").empty());
    const auto profiles = device_profiles("ABC-1 1b1d9381,guest");
    assert(profiles.at("uuid") == "ABC-1" && profiles.at("profiles") == "1b1d9381,guest");
    const auto follow_default = device_follow_size("default off");
    assert(follow_default.at("uuid") == "default" && follow_default.at("follow") == "off");
    const auto follow = device_follow_size("ABC-1 on");
    assert(follow.at("uuid") == "ABC-1" && follow.at("follow") == "on");
    assert(device_follow_size("ABC-2").at("follow").empty());

    const auto app = app_entry("PPSA01234 hidden Some Store App");
    assert(app.at("id") == "PPSA01234" && app.at("state") == "hidden" && app.at("name") == "Some Store App");
    const auto gone = app_entry("CUSA01234 hidden");
    assert(gone.at("id") == "CUSA01234" && gone.at("state") == "hidden" && gone.at("name").empty());

    // SEATS: the controllers and the profiles apart, anything else left out (the lines themselves: seat_list_test).
    const auto seated = seats({"pad nr=2 uuid=ABC-1 state=on as=1b1d9381 problem=-", "profile id=1b1d9381 signed_in=1 front=1",
                               "pad uuid=ABC-2", "profile front=1", "padded nr=1", "profiles id=1", ""});
    assert(seated.pads.size() == 1 && seated.pads[0].at("nr") == "2" && seated.pads[0].at("problem") == "-");
    assert(seated.profiles.size() == 1 && seated.profiles[0].at("id") == "1b1d9381" && seated.profiles[0].at("front") == "1");
    assert(!seated.pass);
    // The pass line: one with its state, the last of them; one without a state is left out.
    const auto passing = seats({"pass state=pending guest=ABC-1 holder=ABC-2 left=40", "pass guest=ABC-3", "passes state=idle"});
    assert(passing.pass && passing.pass->at("state") == "pending" && passing.pass->at("guest") == "ABC-1" &&
           passing.pass->at("left") == "40");
    assert(seats({"pass state=pending", "pass state=guest guest=ABC-1"}).pass->at("state") == "guest");
    assert(seats({"pass state=guest guest=ABC-1 holder=ABC-2 as=1b1d9381 left=- waits=0"}).pass->at("as") == "1b1d9381");
    assert(!seats({"pass guest=ABC-1", "pass"}).pass);

    // LINKS: a list of numbers with "-" for an unknown one.
    assert((number_list("12,-,40") == std::vector<int>{12, -1, 40}));
    assert((number_list("7") == std::vector<int>{7}));
    assert(number_list("none").empty() && number_list("").empty());
    // One step whose round trip isn't known is one value, as its "lost" is: the two lists stay as long as each other.
    assert((number_list("-") == std::vector<int>{-1}));
    assert((number_list("1,,x,2a,-3,1234567890,5") == std::vector<int>{1, -1, -1, -1, -1, -1, 5}));
    assert((number_list("1,2,3,4", 2) == std::vector<int>{1, 2}));
    const auto link = fields("uuid=ABC-1 internet=1 step=2 rtt=15,-,40 lost=0,3,0", {});
    assert(link.at("uuid") == "ABC-1" && link.at("internet") == "1" && link.at("step") == "2");
    assert((number_list(link.at("rtt")) == std::vector<int>{15, -1, 40}) && (number_list(link.at("lost")) == std::vector<int>{0, 3, 0}));

    assert(tail("short", 100) == "short");
    assert(tail("line one\nline two\nline three\n", 15) == "line three\n");

    std::cout << "PASS web_lines_test\n";
}
