// SPDX-License-Identifier: GPL-3.0-only
// Two threads at chosen steps of the functions Sunshine's session::start, stop and join call on the PS5 (patch 0049).
// Nothing here sleeps to "make it likely": a thread goes on only when the other one has said where it is.
#include "control/session_run.hpp"
#include <cassert>
#include <thread>
using namespace prospero;

namespace {
enum class State { stopped, stopping, starting, running };
constexpr RunStates<State> states{State::stopped, State::stopping, State::starting, State::running};

// What a stopper thread does, as the RTSP server's end_sessions does it: stop, then join if the session ran.
struct Stopper {
    std::atomic<State> &state;
    std::atomic<unsigned> &running;
    std::atomic<bool> waiting{false};  // it is in stop()'s wait, looking at a session that is being set up
    std::atomic<bool> done{false};
    bool stopped = false, last = false;
    unsigned seen = 0;  // the count right after it left
    std::thread thread{};

    Stopper(std::atomic<State> &state, std::atomic<unsigned> &running) : state(state), running(running) {}

    void go() {
        thread = std::thread([this] {
            stopped = stop_when_started(state, states, [this] {
                waiting = true;
                std::this_thread::yield();
            });
            if (stopped) {
                last = leave_running(running);
                seen = running.load();
            }
            done = true;
        });
    }
    // Until it either waits in stop() or is through.
    void until_waiting_or_done() const {
        while (!waiting && !done) std::this_thread::yield();
    }
};
}  // namespace

int main() {
    // A session that starts and ends with nobody in between.
    {
        std::atomic<State> state{State::starting};
        std::atomic<unsigned> running{0};
        assert(publish_running(state, states, running));
        assert(state == State::running && running == 1);
        std::atomic<State> second{State::starting};
        assert(!publish_running(second, states, running) && running == 2);
        assert(stop_when_started(state, states, [] {}));
        assert(state == State::stopping);
        // Stopped twice: the second call stops nothing.
        assert(!stop_when_started(state, states, [] {}));
        assert(!leave_running(running));
        assert(stop_when_started(second, states, [] {}) && leave_running(running) && running == 0);
    }

    // A close that falls into STARTING: it waits for the start to be done, and only then stops and leaves. While the
    // session is being set up the count is untouched.
    {
        std::atomic<State> state{State::starting};
        std::atomic<unsigned> running{0};
        Stopper stopper{state, running};
        stopper.go();
        stopper.until_waiting_or_done();
        assert(stopper.waiting && !stopper.done);  // it waits; it did not go through a session that isn't up
        assert(running == 0 && state == State::starting);
        assert(publish_running(state, states, running));
        stopper.thread.join();
        assert(stopper.stopped && stopper.last && stopper.seen == 0);
        assert(state == State::stopping && running == 0);
    }

    // A close that comes in right as RUNNING is published: the stopper stands ready before the session counts, and is
    // let through at the last step of the start. Whatever it then does, the session was on the count before it could
    // leave it: the count goes 1, then 0, and its end is seen as the last one's.
    {
        std::atomic<State> state{State::starting};
        std::atomic<unsigned> running{0};
        Stopper stopper{state, running};
        const bool first = publish_running(state, states, running, [&] {
            // The session counts and RUNNING is not out yet. The stopper comes now and must find it still being set up.
            stopper.go();
            stopper.until_waiting_or_done();
            assert(!stopper.done);
            assert(running == 1);
        });
        stopper.thread.join();
        assert(first && stopper.stopped);
        assert(stopper.last);        // counted, then left: it was the last
        assert(stopper.seen == 0);   // and never below zero
        assert(running == 0 && state == State::stopping);
    }

    // A session whose start fails: a waiting stopper goes on, stops nothing, and leaves no count that was never taken.
    {
        std::atomic<State> state{State::starting};
        std::atomic<unsigned> running{1};  // another session runs
        Stopper stopper{state, running};
        stopper.go();
        stopper.until_waiting_or_done();
        assert(stopper.waiting && !stopper.done);
        start_failed(state, states);
        stopper.thread.join();
        assert(!stopper.stopped && running == 1 && state == State::stopped);
    }
    return 0;
}
