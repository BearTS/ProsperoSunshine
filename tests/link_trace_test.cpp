// SPDX-License-Identifier: GPL-3.0-only
#include "control/link_trace.hpp"
#include <cassert>
using namespace prospero;

int main() {
    using Sample = LinkTrace::Sample;
    LinkTrace trace;
    assert(trace.samples("a").empty());

    // A stream's first requests are its start's: they are no loss. Nothing is finished within the first step.
    trace.observe({{"a", {12, 2}}}, 100);
    trace.observe({{"a", {15, 2}}}, 101);
    assert(trace.samples("a").empty());
    // The step ends: its worst round trip, no request.
    trace.observe({{"a", {9, 2}}}, 102);
    assert((trace.samples("a") == std::vector<Sample>{{15, 0}}));
    // Requests count in the step they came in, and a round trip that isn't known doesn't hide one that is.
    trace.observe({{"a", {-1, 5}}}, 103);
    trace.observe({{"a", {40, 5}}}, 104);
    assert((trace.samples("a") == std::vector<Sample>{{15, 0}, {9, 3}}));
    trace.observe({{"a", {-1, 5}}}, 105);
    trace.observe({{"a", {30, 6}}}, 106);
    assert((trace.samples("a") == std::vector<Sample>{{15, 0}, {9, 3}, {40, 0}}));

    // Steps nobody looked in show nothing, they are not stretched over.
    trace.observe({{"a", {20, 6}}}, 112);
    assert((trace.samples("a") == std::vector<Sample>{{15, 0}, {9, 3}, {40, 0}, {30, 1}, {-1, 0}, {-1, 0}}));

    // A second stream has its own samples; one that is no longer named is forgotten, and comes back as a new one.
    trace.observe({{"a", {20, 6}}, {"b", {70, 0}}}, 113);
    trace.observe({{"b", {80, 1}}}, 114);
    assert(trace.samples("a").empty());
    assert((trace.samples("b") == std::vector<Sample>{{70, 0}}));
    trace.observe({{"a", {5, 40}}, {"b", {80, 1}}}, 116);
    assert(trace.samples("a").empty());
    assert((trace.samples("b") == std::vector<Sample>{{70, 0}, {80, 1}}));

    // No more than kKeep samples, the oldest go; a long gap doesn't grow it either.
    LinkTrace full;
    for (long long second = 0; second < 2 * static_cast<long long>(LinkTrace::kKeep) * LinkTrace::kStep; ++second)
        full.observe({{"a", {static_cast<int>(second), 0}}}, second);
    assert(full.samples("a").size() == LinkTrace::kKeep);
    assert(full.samples("a").back().rtt_ms == 2 * static_cast<int>(LinkTrace::kKeep) * LinkTrace::kStep - 3);
    full.observe({{"a", {1, 0}}}, 1000000);
    assert(full.samples("a").size() == LinkTrace::kKeep);
    assert(full.samples("a").back().rtt_ms == -1);
    // A clock that went back starts the step anew.
    full.observe({{"a", {7, 0}}}, 10);
    full.observe({{"a", {8, 0}}}, 12);
    assert(full.samples("a").size() == LinkTrace::kKeep);
    assert(full.samples("a").back().rtt_ms == 7);

    // The control socket's line.
    assert(link_line("UUID-A", false, {}) == "uuid=UUID-A internet=0 step=2 rtt=none lost=none");
    // A single step without a known round trip is not "no step yet".
    assert(link_line("UUID-A", false, {{-1, 0}}) == "uuid=UUID-A internet=0 step=2 rtt=- lost=0");
    assert(link_line("UUID-A", true, {{15, 0}, {-1, 3}, {40, 0}}) == "uuid=UUID-A internet=1 step=2 rtt=15,-,40 lost=0,3,0");
    assert(link_line("", false, {{15, 0}}) == "uuid=- internet=0 step=2 rtt=15 lost=0");
    assert(link_line("two words", false, {{15, -4}}) == "uuid=- internet=0 step=2 rtt=15 lost=0");
    return 0;
}
