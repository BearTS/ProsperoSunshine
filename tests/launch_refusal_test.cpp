// SPDX-License-Identifier: GPL-3.0-only
// The message Moonlight shows when another title is open on the console (src/apps/launch_refusal.hpp).
#include "apps/launch_refusal.hpp"
#include <cassert>
#include <cstdio>

int main() {
    using prospero::OpenTitle;
    using prospero::launch_refusal;
    assert(launch_refusal("RetroArch", "ProsperoStore", OpenTitle::in_front) ==
           "RetroArch is open on the console, and starting ProsperoStore would close it. Close it first, or pick PS5 Screen to "
           "go on with it.");
    assert(launch_refusal("Astro Bot", "Playden", OpenTitle::behind) ==
           "Astro Bot is still open on the console, and starting Playden would close it. Close it first, or pick PS5 Screen to "
           "go on with it.");
    // A title hidden from the device, or one without a name in the list, isn't named.
    assert(launch_refusal("", "Playden", OpenTitle::in_front).starts_with("Another title is open on the console, and starting Playden"));
    assert(launch_refusal("RetroArch", "", OpenTitle::in_front).find("starting this one would close it") != std::string::npos);
    // Another stream's app runs: picking it joins it.
    using prospero::running_refusal;
    assert(running_refusal("Astro Bot", false) ==
           "Astro Bot is already running. Pick Astro Bot to join it, or wait until its stream ends.");
    assert(running_refusal("", true) == running_refusal("Astro Bot", true));
    assert(running_refusal("", true).starts_with("PS5 Screen is already streaming. Pick a PS5 Screen to join it"));
    // A hidden app isn't named, nor offered.
    assert(running_refusal("", false) == "Another app is already running on this host. Start this one once its stream has ended.");
    std::puts("PASS: launch refusal message");
    return 0;
}
