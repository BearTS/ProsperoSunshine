// SPDX-License-Identifier: GPL-3.0-only
// What a paired device's serverinfo names as running, and what its /launch of an app does, while the console may stream
// to several devices at once (Sunshine patch 0053). Portable, tested in tests/running_view_test.cpp.
//
// Moonlight asks to quit what serverinfo names before it starts anything else, and after the Quit it asks serverinfo again:
// is anything still named, it shows "The running game wasn't started by this PC" and starts nothing. So a device is shown
// only what it may go on with or quit: its own stream's app, or the game it left running. Another device's stream is not
// named to it; it joins that one by picking the app, which /launch then treats as /resume.
#pragma once

namespace prospero {

inline constexpr int plain_screen_app = 1;  // "PS5 Screen", the console's screen without a profile's card

// What the host knows when a paired device asks serverinfo over HTTPS.
struct RunningFacts {
    bool live_card = false;  // the device has a card's stream, or a card's launch on its way to one
    int card = 0;            // that card's ID as the device launched or resumed it, 0 once it no longer has the card
    bool streams = false;    // the device has a session, also one being set up, or a launch on its way to one
    int running = 0;         // the session app marked running, 0 when none
    int left = 0;            // the game a stream left running (close_game_on_quit), 0 when none
    int own_left = 0;        // the same game when this device's launch started it, else 0
    bool hides_screen = false;  // the device's cards replace the plain "PS5 Screen"
};

// The app ID serverinfo names as running to the device; 0 says the host is free.
// 1. Its card while that card's stream runs or is on its way.
// 2. Else, while it streams or its launch is on its way, what runs (the plain screen not to a device whose cards replace it).
// 3. Else the game it left running, while no stream runs: it may resume or quit that one.
// 4. Else nothing, also while other devices stream: what they run is joined by picking it (launch_step).
constexpr int shown_running(const RunningFacts &facts) {
    if (facts.live_card) return facts.card;
    if (facts.streams) {
        const int app = facts.running > 0 ? facts.running : facts.left;
        return app == plain_screen_app && facts.hides_screen ? 0 : app;
    }
    if (facts.running <= 0 && facts.own_left > 0) return facts.own_left;
    return 0;
}

enum class LaunchStep {
    start,   // start the app as before
    join,    // join what runs or was left running, as /resume does
    refuse,  // another app runs: the device can join that one, not start this one
};

// What a /launch of an app does (a card is decided before: it always joins). app: the ID the device asked for. running: the
// session app marked running, 0 when none. left: the game a stream left running, 0 when none.
// The plain "PS5 Screen" streams what is in front, so it joins whatever runs or was left: starting it would forget the
// left game, and with it the Quit of the device that started that game. A game left running that nobody streams doesn't
// stop another title's start here: the start itself refuses while a title is open (launch_refusal.hpp).
constexpr LaunchStep launch_step(int app, int running, int left) {
    const int current = running > 0 ? running : left;
    if (current <= 0) return LaunchStep::start;
    if (app == current || app == plain_screen_app) return LaunchStep::join;
    return running > 0 ? LaunchStep::refuse : LaunchStep::start;
}

}  // namespace prospero
