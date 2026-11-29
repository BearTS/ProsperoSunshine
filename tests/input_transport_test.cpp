// SPDX-License-Identifier: GPL-3.0-only
// The queue under test is the one Sunshine's input uses on the PS5 (patch 0047). The worker below is its
// passthrough_queued_messages: up to 32 packets a turn, a handover that is owed before each of them (patch 0050; there
// one step with taking the packet, under a lock, which one thread can't show), then it hands itself on through the task
// queue, which here is a list the test runs step by step, so that a task can be put in front of or behind another at
// will.
#include "input/input_transport.hpp"
#include <cassert>
#include <deque>
#include <functional>
#include <iterator>
#include <string>
#include <vector>
using namespace prospero;

namespace {
using Queue = TransportQueue<int, std::string>;
constexpr int old_session = 1, new_session = 2;

// Sunshine batches nothing in these tests unless told to.
Batched no_batch(std::string &, const std::string &) { return Batched::no; }

struct Input {
    Queue packets;
    std::deque<std::function<void()>> tasks;  // the task pool: one thread, in order
    std::vector<std::string> passed;          // what reached the platform
    int gamepads = 0;                         // made by packets, as a controller's first packet does
    bool destroyed = false;
    std::function<void(const std::string &)> during;  // what happens elsewhere while a packet is passed on
    bool handover_owed = false;                        // left by the next session's alloc, with its bind
    std::vector<std::string> log;                      // packets passed on and handovers done, in order

    void push(const std::string &packet, int from) {
        if (packets.push(packet, from) == Queue::Push::schedule) tasks.push_back([this] { work(); });
    }
    // passthrough_queued_messages
    void work() {
        for (int processed = 0; processed < 32; ++processed) {
            take_over();
            const auto packet = packets.pop(no_batch);
            if (!packet) return;
            passed.push_back(*packet);
            log.push_back(*packet);
            ++gamepads;
            if (during) during(*packet);
        }
        if (packets.hand_on()) tasks.push_back([this] { work(); });
    }
    // input::alloc for a session that takes the input over: the bind, the handover owed with it, and the task for it
    void resume(int session) {
        packets.bind(session);
        handover_owed = true;
        tasks.push_back([this] { take_over(); });
    }
    // take_over: the handover, once, by whoever comes first
    void take_over() {
        if (!handover_owed) return;
        handover_owed = false;
        log.push_back("handover");
    }
    // destroy_gamepads, as a task
    void destroy() {
        tasks.push_back([this] {
            gamepads = 0;
            destroyed = true;
            packets.retire();
        });
    }
    void run_one() {
        auto task = std::move(tasks.front());
        tasks.pop_front();
        task();
    }
    void run_all() {
        while (!tasks.empty()) run_one();
    }
};
}  // namespace

int main() {
    // Nothing is taken before a session has the input.
    {
        Queue queue;
        assert(queue.push("early", old_session) == Queue::Push::dropped);
        assert(queue.size() == 0 && !queue.pop(no_batch));
    }

    // One session: the first packet starts a worker, the following ones wait for it, and when the queue is empty the next
    // packet starts a new one.
    {
        Input input;
        input.packets.bind(old_session);
        assert(input.packets.push("a", old_session) == Queue::Push::schedule);
        assert(input.packets.push("b", old_session) == Queue::Push::queued);
        assert(*input.packets.pop(no_batch) == "a" && *input.packets.pop(no_batch) == "b");
        assert(!input.packets.pop(no_batch));
        assert(input.packets.push("c", old_session) == Queue::Push::schedule);
    }

    // An old packet processed after the rebind: the old session queued it, the new session took the input over before the
    // worker got to it. It is dropped; the new session's packets pass, the old session's later ones aren't queued at all.
    {
        Input input;
        input.packets.bind(old_session);
        input.push("old: button down", old_session);
        input.packets.bind(new_session);  // input::alloc for the session that resumes
        input.push("new: stick", new_session);
        input.push("old: late", old_session);
        assert(input.packets.size() == 2);  // the old one still waits its turn; the late one never got in
        input.run_all();
        assert((input.passed == std::vector<std::string>{"new: stick"}));
        // The worker that the old packet started served the new session's packet: no second worker was needed, and the
        // queue is free for the next one.
        input.push("new: button", new_session);
        input.run_all();
        assert((input.passed == std::vector<std::string>{"new: stick", "new: button"}));
    }

    // Packets of two sessions never merge: the old one's are gone before batching looks at them.
    {
        Queue queue;
        queue.bind(old_session);
        queue.push("old move", old_session);
        queue.bind(new_session);
        queue.push("new move 1", new_session);
        queue.push("new move 2", new_session);
        const auto merged = queue.pop([](std::string &first, const std::string &later) {
            first += " + " + later;
            return Batched::yes;
        });
        assert(merged && *merged == "new move 1 + new move 2");
        assert(queue.size() == 0);
        // stop leaves the rest for the next turn, no keeps a packet in place and goes on.
        queue.push("a", new_session);
        queue.push("b", new_session);
        queue.push("c", new_session);
        const auto first = queue.pop([](std::string &into, const std::string &later) {
            if (later == "b") return Batched::no;
            into += later;
            return Batched::yes;
        });
        assert(first && *first == "ac" && queue.size() == 1);
        queue.push("d", new_session);
        assert(*queue.pop([](std::string &, const std::string &) { return Batched::stop; }) == "b" && queue.size() == 1);
    }

    // A batch that hands itself on behind the destruction: 40 packets, the worker passes 32 and queues itself again, but
    // the destruction was queued first. When the worker's second turn comes, it passes nothing and makes no gamepad.
    {
        Input input;
        input.packets.bind(old_session);
        for (int i = 0; i < 40; ++i) input.push("packet " + std::to_string(i), old_session);
        assert(input.tasks.size() == 1);
        input.destroy();   // behind the worker's first turn, in front of its second
        input.run_one();   // 32 packets, hands itself on
        assert(input.passed.size() == 32 && input.gamepads == 32 && input.tasks.size() == 2);
        input.run_one();   // the destruction
        assert(input.destroyed && input.gamepads == 0 && input.packets.retired() && input.packets.size() == 0);
        input.run_one();   // the worker's second turn
        assert(input.passed.size() == 32 && input.gamepads == 0 && input.tasks.empty());
        // Nothing gets in afterwards, from anyone, and no session can take a retired input.
        input.push("after", old_session);
        input.packets.bind(new_session);
        input.push("after", new_session);
        assert(input.tasks.empty() && input.packets.size() == 0 && input.gamepads == 0);
    }

    // The same with the worker's second turn queued before the destruction is: it is the old session's time still, the
    // packets pass, and the destruction takes the gamepads they made.
    {
        Input input;
        input.packets.bind(old_session);
        for (int i = 0; i < 40; ++i) input.push("packet " + std::to_string(i), old_session);
        input.run_one();
        input.destroy();
        input.run_all();
        assert(input.passed.size() == 40 && input.destroyed && input.gamepads == 0);
    }

    // A worker that finds only an earlier session's packets is done, and a later packet starts a new one.
    {
        Input input;
        input.packets.bind(old_session);
        input.push("old", old_session);
        input.packets.bind(new_session);
        assert(!input.packets.hand_on());
        input.run_all();
        assert(input.passed.empty());
        assert(input.packets.push("new", new_session) == Queue::Push::schedule);
    }

    // The handover comes before the new session's first packet. The next session binds while a packet of the old one is
    // being passed on (one packet can take long: a keyboard being added), and its first packet arrives before that turn
    // is over, with the handover's task still behind the turn. Passed on first, the packet was let go of by the handover
    // right after it had pressed. What the old session still had queued is dropped.
    {
        Input input;
        input.packets.bind(old_session);
        input.push("old 1", old_session);
        input.push("old 2", old_session);
        input.during = [&](const std::string &packet) {
            if (packet != "old 1") return;
            input.resume(new_session);
            input.push("new 1", new_session);
        };
        input.run_all();
        assert((input.log == std::vector<std::string>{"old 1", "handover", "new 1"}));
    }

    // The same for a turn that was queued before the bind and only runs after it, held up by another client's work on the
    // one input thread, when the new session's first packet is already there: it is ahead of the handover's task too.
    {
        Input input;
        input.packets.bind(old_session);
        input.push("old 1", old_session);  // queues the turn
        input.resume(new_session);         // the handover's task is behind it
        input.push("new 1", new_session);
        input.run_all();
        assert((input.log == std::vector<std::string>{"handover", "new 1"}));
    }

    // Two sessions in a row before the input thread got to either handover: one handover, then the last one's packets.
    {
        Input input;
        input.packets.bind(old_session);
        input.resume(new_session);
        input.resume(3);
        input.push("stale", new_session);
        input.push("third 1", 3);
        input.run_all();
        assert((input.log == std::vector<std::string>{"handover", "third 1"}));
    }

    // Timers: one started for the old session does nothing after the new one took over, nor after the destruction; one
    // started for the session that has the input still acts.
    {
        Queue queue;
        queue.bind(old_session);
        const auto old_timer = queue.epoch();
        assert(queue.current(old_timer));
        queue.bind(new_session);
        const auto new_timer = queue.epoch();
        assert(!queue.current(old_timer) && queue.current(new_timer));
        // The same session binding again (it can't, but an epoch is cheap) is a new epoch too.
        queue.bind(new_session);
        assert(!queue.current(new_timer));
        const auto last_timer = queue.epoch();
        queue.retire();
        assert(!queue.current(last_timer) && !queue.current(queue.epoch()));
    }
    return 0;
}
