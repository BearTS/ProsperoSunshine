// SPDX-License-Identifier: GPL-3.0-only
// A stream session's way from "being set up" to running and out again, as Sunshine's session::start, stop and join walk
// it on the PS5 (patch 0049), kept apart so that the tests can stand a second thread at any step
// (tests/session_run_test.cpp drives these same functions).
//
// A session is in a slot of the RTSP server before it runs, and whoever ends sessions (a quit, the control socket, the
// server's own sweep) may pick it up at any moment. Two things keep that safe:
// - Until its start is done it is STARTING, and stop() waits. The wait holds no lock: start itself asks for the slots.
// - It is counted among the running sessions before RUNNING is published. Published first, a stop and join that came in
//   right then took it off the count before it was on it: the count wrapped below zero, the last session's end was
//   missed for good, and the start then counted a session that had already left.
// Portable.
#pragma once
#include <atomic>

namespace prospero {

template <class State>
struct RunStates {
    State stopped, stopping, starting, running;
};

// The end of start(): the session counts, then it runs. Returns whether it is the first running one. `counted` is called
// in between, for a test to stand another thread there; the host passes nothing.
template <class State, class Count, class Counted>
bool publish_running(std::atomic<State> &state, const RunStates<State> &states, std::atomic<Count> &running, Counted &&counted) {
    const bool first = ++running == 1;
    counted();
    state.store(states.running, std::memory_order_release);
    return first;
}

template <class State, class Count>
bool publish_running(std::atomic<State> &state, const RunStates<State> &states, std::atomic<Count> &running) {
    return publish_running(state, states, running, [] {});
}

// start() failed: no longer being set up, and it never ran.
template <class State>
void start_failed(std::atomic<State> &state, const RunStates<State> &states) {
    state.store(states.stopped, std::memory_order_release);
}

// stop(): waits while the session is being set up (`wait` is called for each look, it sleeps or yields), then stops a
// running one. Returns whether this call stopped it: not one that was stopping or stopped already, nor one whose start
// failed.
template <class State, class Wait>
bool stop_when_started(std::atomic<State> &state, const RunStates<State> &states, Wait &&wait) {
    while (state.load(std::memory_order_acquire) == states.starting) wait();
    State expected = states.running;
    return state.compare_exchange_strong(expected, states.stopping);
}

// join(): the session leaves the count. Returns whether it was the last running one.
template <class Count>
bool leave_running(std::atomic<Count> &running) {
    return --running == 0;
}

}  // namespace prospero
