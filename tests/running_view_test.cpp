// SPDX-License-Identifier: GPL-3.0-only
// What serverinfo names as running to each paired device, and what a /launch of an app does (src/apps/running_view.hpp).
#include "apps/running_view.hpp"
#include <cstdio>

using prospero::launch_step;
using prospero::LaunchStep;
using prospero::RunningFacts;
using prospero::shown_running;

constexpr int game = 0x2f1a3b4c, other_game = 0x1c2d3e4f, card = 0x41234567;

// Nothing runs: free for everybody.
static_assert(shown_running({}) == 0);

// The device's own stream: what runs, also a game it joined.
static_assert(shown_running({.streams = true, .running = game}) == game);
static_assert(shown_running({.streams = true, .running = 1}) == 1);
// The plain screen isn't named to a device whose cards replace it.
static_assert(shown_running({.streams = true, .running = 1, .hides_screen = true}) == 0);
// A launch on its way to a left game it resumed.
static_assert(shown_running({.streams = true, .left = game}) == game);

// Its card's stream: the card as it launched it, whatever runs; 0 once it no longer has that card.
static_assert(shown_running({.live_card = true, .card = card, .streams = true, .running = game}) == card);
static_assert(shown_running({.live_card = true, .card = 0, .streams = true, .running = game}) == 0);

// Another device streams: not named, so Moonlight neither asks to quit it nor fails the Quit's check; picking joins.
static_assert(shown_running({.running = game}) == 0);
static_assert(shown_running({.running = 1}) == 0);
// The game a device left running: named to that device only, so that it may resume or quit it.
static_assert(shown_running({.left = game, .own_left = game}) == game);
static_assert(shown_running({.left = game}) == 0);
// ... and not while another device streams it: its Quit would end nothing of theirs, and Moonlight then shows an error.
static_assert(shown_running({.running = game, .left = game, .own_left = game}) == 0);

// /launch with nothing running or left: starts.
static_assert(launch_step(game, 0, 0) == LaunchStep::start);
static_assert(launch_step(1, 0, 0) == LaunchStep::start);
// What runs, picked by a device that wasn't shown it: joins as /resume does.
static_assert(launch_step(game, game, 0) == LaunchStep::join);
static_assert(launch_step(1, 1, 0) == LaunchStep::join);
// The left game, picked: joins, the device that started it stays the one that may close it.
static_assert(launch_step(game, 0, game) == LaunchStep::join);
// The plain screen shows what is in front: it joins what runs or was left, and doesn't forget the left game.
static_assert(launch_step(1, game, 0) == LaunchStep::join);
static_assert(launch_step(1, 0, game) == LaunchStep::join);
// Another app while one runs: refused, with how to join (launch_refusal.hpp).
static_assert(launch_step(other_game, game, 0) == LaunchStep::refuse);
static_assert(launch_step(game, 1, 0) == LaunchStep::refuse);
static_assert(launch_step(other_game, game, game) == LaunchStep::refuse);
// Another title while a game is left running that nobody streams: the start decides (it refuses while that one is open).
static_assert(launch_step(other_game, 0, game) == LaunchStep::start);

int main() {
    std::puts("PASS: running view");
    return 0;
}
