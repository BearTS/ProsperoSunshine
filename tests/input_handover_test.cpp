// SPDX-License-Identifier: GPL-3.0-only
// What a client's input lets go of when its next session takes it over (src/input/input_handover.hpp, Sunshine patch 0050).
#include "input/input_handover.hpp"
#include <bitset>
#include <cassert>
#include <vector>
using namespace prospero;

namespace {
constexpr int key_w = 0x57, key_a = 0x41, key_shift = 0xA0;
std::bitset<256> keys(std::initializer_list<int> held) {
    std::bitset<256> bits;
    for (int key : held) bits.set(key);
    return bits;
}
}  // namespace

int main() {
    // A keyboard player holds W and Shift, the network drops, the client is back before its old session's ping timeout:
    // the new session takes the input over, and what the old one held comes up.
    assert(let_go_at_handover(keys({key_w, key_shift}), {}) == keys({key_w, key_shift}));

    // Nothing held: nothing to let go of.
    assert(let_go_at_handover(keys({}), {}).none());

    // A second device holds A: it isn't this client's, it stays down.
    assert(let_go_at_handover(keys({key_w}), {keys({key_a})}) == keys({key_w}));

    // Both devices hold W on the shared keyboard: Sunshine counts it once, so it stays down for the other device, which
    // lets it go itself. Shift, held only by this client, comes up.
    assert(let_go_at_handover(keys({key_w, key_shift}), {keys({key_a}), keys({key_w})}) == keys({key_shift}));

    // Mouse buttons the same way (the input's six buttons on the shared mouse).
    const std::bitset<6> left{0b000010}, right{0b001000};
    assert(let_go_at_handover(left | right, {right}) == left);
    assert(let_go_at_handover(left, {std::bitset<6>{}}) == left);
    return 0;
}
