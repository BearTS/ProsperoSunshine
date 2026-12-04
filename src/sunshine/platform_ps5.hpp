// SPDX-License-Identifier: GPL-3.0-only
// What the PS5 platform (input_seats_ps5.cpp, input_pads_ps5.cpp) offers the host's own code, beside Sunshine's platf
// interface.
#pragma once

#include "control/seat_list.hpp"
#include "input/pad_release.hpp"
#include "input/pass_control.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace platf {

// Who plays as what, for the control socket's SEATS and the web page's Players view (control/seat_list.hpp): the host's
// controllers by slot, and of each of these console profiles whether it is signed in, in front and the host's. Asks the
// console (the bus for each controller's profile, the user service for the rest), so not more often than a page polls.
prospero::SeatFacts seat_facts(const std::vector<uint32_t> &profiles);

// Takes the controllers of the paired device with this certificate off the console, with its own keyboard and mouse once
// none of them is left on it; its stream goes on. Each is added again at a new press (not at the next packet of one held
// while it was taken off), as a new controller is. The profile the host seated one in is the host's to sign out as after
// any last controller (profile_rules.hpp, sign_out). Returns how many went and how many the console refused to remove:
// those stay on the console as they were, and the call can be made again (input/pad_release.hpp). For a stream nobody
// plays on, whose controller would otherwise keep its profile.
prospero::ReleaseCount release_pads(const std::string &cert);

// The web page's Accept, Decline and Take back for passing the controller (input/pass_control.hpp), for the request or turn
// of the guest device with this certificate. Answers done, or why nothing was done.
prospero::PassAnswer pass_command(prospero::PassAction action, const std::string &guest_cert);

// A paired device's profiles changed, by its certificate: each of its controllers sitting in a profile the device no
// longer has leaves it and only watches until a press joins it as one it still has. The stream goes on. `added` are the
// profiles it got beside those it had (none when it could choose freely before), passed only while the device streams:
// it is told at once.
void profiles_changed(const std::string &cert, const std::vector<uint32_t> &added);

// Whether the paired device with this certificate gets "PS5 Screen" (control/menu_access.hpp): yes while the console's
// menus aren't chosen, for a device that can choose freely or isn't set, and for one with a profile that reaches the menus.
bool screen_offered_to(const std::string &cert);

// Before a game starts for the paired device with this certificate: while nobody is in front on the console, one of the
// device's own profiles is signed in if it isn't. The profile the game should start for, else 0.
// title: the title about to start, so the profile isn't signed out while it is open.
uint32_t sign_in_for_launch(const std::string &cert, const std::string &title);

}  // namespace platf
