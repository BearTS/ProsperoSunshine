// SPDX-License-Identifier: GPL-3.0-only
// What a client's input lets go of when its next session takes it over (Sunshine patch 0050; tests/input_handover_test.cpp).
//
// Sunshine keeps a client's input by its certificate, and a session of the same client that starts while the old one is
// still there (a reconnect within the ping timeout) takes it over (rebind_input). Since patches 0046 and 0047 the old
// session's end no longer resets an input that isn't its own any more, and its last packets are dropped, its releases
// among them: a key, a mouse button or the keyboard pad's stick it held stayed down until pressed again. So the input
// lets go of what it held as the new session takes it, on the input thread and before the new session's first packet
// (that thread takes its tasks in order, and the handover is queued before the new session can send anything):
// - its gamepads and its keyboard pad, which are its own;
// - the keys and mouse buttons it holds on the console's keyboard and mouse, but not one that another client's input
//   holds too: Sunshine counts a key as held once, whoever holds it, and that client's key would come up under it.
// Portable.
#pragma once
#include <bitset>
#include <cstddef>
#include <vector>

namespace prospero {

// The keys (or mouse buttons) to let go of at the handover: those `own` holds that none of `others` holds.
template <std::size_t N>
std::bitset<N> let_go_at_handover(const std::bitset<N> &own, const std::vector<std::bitset<N>> &others) {
    std::bitset<N> let_go = own;
    for (const auto &other : others) let_go &= ~other;
    return let_go;
}

}  // namespace prospero
