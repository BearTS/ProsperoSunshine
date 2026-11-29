// SPDX-License-Identifier: GPL-3.0-only
#include "control/session_end.hpp"
#include <algorithm>
#include <cassert>
#include <memory>
#include <set>
#include <string>
#include <vector>
using namespace prospero;

namespace {
// The RTSP server's slots and Sunshine's kept inputs as patches 0045 and 0046 handle them, with the decisions taken from
// session_end.hpp: a slot goes in at ANNOUNCE, its session takes its input when it starts (the client's kept one if there
// is one), and ending sessions takes them out of their slots first and looks at what is left afterwards.
struct Host {
    struct Session {
        std::string cert;
        int input = 0;       // 0 until it started
        int transport = 0;   // its feedback queue, 0 until it started
    };
    std::vector<std::shared_ptr<Session>> slots;
    std::map<std::string, int> kept;        // each client's kept input
    std::map<int, int> input_transport;     // which session's queue an input answers to
    std::set<int> removed_inputs, reset_inputs;
    bool app = false;
    int next = 1;

    std::shared_ptr<Session> announce(const std::string &cert) {
        auto session = std::make_shared<Session>();
        session->cert = cert;
        slots.push_back(session);  // the slot first, as ANNOUNCE does
        app = true;
        return session;
    }
    void start(Session &session) {
        const auto found = kept.find(session.cert);
        session.input = found != kept.end() ? found->second : (kept[session.cert] = next++);
        session.transport = next++;
        input_transport[session.input] = session.transport;  // new, or rebound to the session that resumed it
    }
    std::vector<std::string> slot_clients() const {
        std::vector<std::string> clients;
        for (const auto &slot : slots) clients.push_back(slot->cert);
        return clients;
    }
    // end_sessions: the sessions are out of their slots already.
    void end(const std::vector<std::shared_ptr<Session>> &sessions, const std::string &client = {}) {
        std::vector<std::string> ended;
        if (!client.empty()) ended.push_back(client);
        for (const auto &session : sessions) {
            if (session->input && resets_input(input_transport[session->input], session->transport)) reset_inputs.insert(session->input);
            ended.push_back(session->cert);
        }
        const auto left = slot_clients();
        for (const auto &cert : ended)
            if (client_gone(cert, left)) remove_kept(cert);
        if (last_session_gone(left.size())) {
            app = false;
            while (!kept.empty()) remove_kept(kept.begin()->first);
        }
    }
    void remove_kept(const std::string &cert) {
        const auto found = kept.find(cert);
        if (found == kept.end()) return;
        removed_inputs.insert(found->second);
        kept.erase(found);
    }
    std::shared_ptr<Session> take(const std::shared_ptr<Session> &session) {
        slots.erase(std::remove(slots.begin(), slots.end(), session), slots.end());
        return session;
    }
    std::vector<std::shared_ptr<Session>> take_client(const std::string &cert) {
        std::vector<std::shared_ptr<Session>> taken;
        for (const auto &slot : slots)
            if (slot->cert == cert) taken.push_back(slot);
        for (const auto &session : taken) take(session);
        return taken;
    }
};
}  // namespace

int main() {
    assert(client_gone("a", {}));
    assert(client_gone("a", {"b", "c"}));
    assert(!client_gone("a", {"b", "a"}));
    // Nothing is kept by an empty certificate.
    assert(!client_gone("", {}));
    assert(last_session_gone(0) && !last_session_gone(1));

    // A second device leaves while the first streams on: its kept input goes, the first one's and the app stay.
    {
        Host host;
        auto a = host.announce("a");
        host.start(*a);
        auto b = host.announce("b");
        host.start(*b);
        host.end({host.take(b)});
        assert(host.removed_inputs.count(b->input) && !host.removed_inputs.count(a->input));
        assert(host.app && host.kept.count("a") && !host.kept.count("b"));
        host.end({host.take(a)});
        assert(!host.app && host.kept.empty() && host.removed_inputs.count(a->input));
    }

    // The last running session ends while another client's session is being set up: it has its slot, so the app stays,
    // and the input it takes a moment later is its own and stays too. (Counting running sessions, this ended the app and
    // removed every kept input.)
    {
        Host host;
        auto old = host.announce("a");
        host.start(*old);
        auto starting = host.announce("b");  // in its slot, not started
        host.end({host.take(old)});
        assert(host.app && host.removed_inputs.count(old->input));
        host.start(*starting);
        assert(!host.removed_inputs.count(starting->input) && host.kept.count("b"));
        // And the other order: it had taken its input already.
        Host other;
        auto first = other.announce("a");
        other.start(*first);
        auto second = other.announce("b");
        other.start(*second);  // started, the old one's end is only looked at now
        other.end({other.take(first)});
        assert(other.app && !other.removed_inputs.count(second->input));
    }

    // The same client reconnects while its old session is still ending. The new session has its slot: the kept input it
    // takes over stays, and the old session's end doesn't reset it, whichever comes first.
    {
        Host host;
        auto old = host.announce("a");
        host.start(*old);
        auto replacement = host.announce("a");
        host.start(*replacement);  // resumes the kept input
        assert(replacement->input == old->input && replacement->transport != old->transport);
        host.end({host.take(old)});
        assert(host.removed_inputs.empty() && host.reset_inputs.empty() && host.app && host.kept.count("a"));
        // The replacement's own end resets and removes it.
        host.end({host.take(replacement)});
        assert(host.reset_inputs.count(replacement->input) && host.removed_inputs.count(replacement->input) && !host.app);

        // The old session's end is looked at while the replacement is in its slot but hasn't started: the input stays
        // kept for it (it is about to resume it), and the old session, still the input's own, resets it.
        Host early;
        auto first = early.announce("a");
        early.start(*first);
        auto second = early.announce("a");
        early.end({early.take(first)});
        assert(early.removed_inputs.empty() && early.reset_inputs.count(first->input));
        early.start(*second);
        assert(second->input == first->input);
    }

    // One client's sessions are ended (a quit while another streams, ENDSTREAM, UNPAIR): its slots are taken together,
    // also one that is being set up, and its kept input goes with them even if none of them had started.
    {
        Host host;
        auto other = host.announce("b");
        host.start(*other);
        auto running = host.announce("a");
        host.start(*running);
        auto starting = host.announce("a");
        const auto taken = host.take_client("a");
        assert(taken.size() == 2);
        host.end(taken, "a");
        assert(host.removed_inputs.count(running->input) && !host.kept.count("a") && host.app);
        (void)starting;
        // A session of that client that announces after its slots were taken finds nothing kept: an input of its own.
        auto later = host.announce("a");
        host.start(*later);
        assert(later->input != running->input && !host.removed_inputs.count(later->input));
        // If it announced before the look at what is left, it keeps what it takes.
        Host raced;
        auto one = raced.announce("a");
        raced.start(*one);
        const auto ending = raced.take_client("a");
        auto next = raced.announce("a");
        raced.start(*next);  // resumes the kept input before the old sessions' end is looked at
        raced.end(ending, "a");
        assert(raced.removed_inputs.empty() && raced.reset_inputs.empty() && raced.kept.count("a") && raced.app);
    }

    // Who may reset an input: the session it answers to, and never one that never ran.
    assert(resets_input(7, 7));
    assert(!resets_input(8, 7));
    assert(!resets_input(0, 0));
    const auto queue = std::make_shared<int>(1), newer = std::make_shared<int>(2);
    assert(resets_input(queue, queue) && !resets_input(newer, queue) && !resets_input(queue, std::shared_ptr<int>()));

    // A removed client's launches: refused when granted before the removal or within a moment of it, not once the
    // device was paired again; other clients aren't touched; old removals are forgotten.
    {
        using clock = Revocations::clock;
        const clock::time_point t0 = clock::time_point() + std::chrono::hours(1);
        Revocations revoked;
        assert(!revoked.refused("a", t0));
        revoked.revoke("a", t0);
        assert(revoked.refused("a", t0 - std::chrono::seconds(8)));
        assert(revoked.refused("a", t0));
        assert(revoked.refused("a", clock::time_point()));  // a launch without a time
        assert(revoked.refused("a", t0 + Revocations::settle));
        assert(!revoked.refused("a", t0 + Revocations::settle + std::chrono::seconds(1)));
        assert(!revoked.refused("b", t0 - std::chrono::seconds(8)));
        revoked.revoke("", t0);
        assert(revoked.size() == 1);
        revoked.revoke("b", t0 + Revocations::keep + std::chrono::seconds(1));
        assert(revoked.size() == 1 && !revoked.refused("a", t0) && revoked.refused("b", t0));
    }

    // The launches on their way to a session, with the calls the RTSP server and the /launch, /resume and /cancel handlers
    // make (patch 0048), in the orders that used to go wrong. `slots` is what the server's slots hold at each look.
    assert(last_session_gone(0) && last_session_gone(0, false) && !last_session_gone(0, true) && !last_session_gone(2, false));

    // /resume was granted, and the last stream ends before its ANNOUNCE: the app stays for the session about to start.
    {
        LaunchReservations launches;
        std::size_t slots = 1;                               // the stream that is about to end
        launches.enter();                                    // /resume: before it looks whether an app runs
        launches.granted(7, "b");                            // its launch is raised
        launches.leave();                                    // the request is answered
        slots = 0;                                           // the last stream ends
        assert(!last_session_gone(slots, launches.held()));  // the app is not marked stopped
        slots = 1;                                           // ANNOUNCE: the new session has its slot
        assert(launches.settled(7));                         // its control connection is there
        assert(!last_session_gone(slots, launches.held()));
        slots = 0;                                           // and when it ends, with nothing on its way
        assert(last_session_gone(slots, launches.held()));
    }

    // The last stream ends while /resume is still being answered, after it saw the app running and before it raised its
    // launch: the same, and if the request then fails, letting go of it ends the app.
    {
        LaunchReservations launches;
        launches.enter();
        assert(!last_session_gone(0, launches.held()));
        launches.granted(7, "b");
        launches.leave();
        assert(!last_session_gone(0, launches.held()));

        LaunchReservations failed;
        failed.enter();
        assert(!last_session_gone(0, failed.held()));
        failed.leave();                                      // refused: nothing was raised
        assert(last_session_gone(0, failed.held()));         // the look that follows ends the app
        failed.leave();                                      // once too often does no harm
        assert(!failed.held());
    }

    // /cancel from one device while RTSP admits another one's session, or has only granted its launch: the quit ends its
    // own sessions and nothing else. Counting clients first and ending the app afterwards closed that session's app.
    {
        LaunchReservations launches;
        // B's session is in its slot (being set up) when A's quit looks at what is left after taking A's slots.
        assert(!last_session_gone(1, launches.held()));
        // B has only been granted its launch.
        launches.granted(7, "b");
        assert(!launches.waiting_for("a") && launches.waiting_for("b"));
        assert(!last_session_gone(0, launches.held()));      // A's quit: the app and the game stay for B
        // A's own launch that still waits goes with its quit; then nothing is left, and the app (and with the policy for
        // it, the game) ends.
        LaunchReservations own;
        own.granted(8, "a");
        assert(own.waiting_for("a") && !own.waiting_for(""));
        assert(own.settled(8));
        assert(last_session_gone(0, own.held()));
    }

    // A launch that was granted and that nobody came for: until it times out the app stays, then it ends.
    {
        LaunchReservations launches;
        launches.enter();
        launches.granted(7, "a");
        launches.leave();
        assert(!last_session_gone(0, launches.held()));
        assert(launches.settled(7));                         // the 10 s are over
        assert(!launches.waiting_for("a") && last_session_gone(0, launches.held()));
    }

    // The end of one launch comes after the next one was granted: A's launch is taken out of the queue (its timeout, or
    // its session's control connection), B's /launch finds none pending, is granted and raised, and only then A's end
    // lets go of "the launch that waits". That was B's: its request returned, found no slot and no hold, and marked the
    // app stopped under the session about to start. A launch is let go by its id, so A's end leaves B's hold alone.
    {
        LaunchReservations launches;
        launches.granted(7, "a");                            // A's launch waits
        launches.enter();                                    // B's /launch is being answered
        launches.granted(8, "b");                            // A's was taken out a moment ago: B's is granted and raised
        assert(!launches.settled(7));                        // A's end arrives late: it lets go of nothing
        launches.leave();                                    // B's request returns
        assert(launches.waiting_for("b") && !last_session_gone(0, launches.held()));  // the app stays for B's session
        assert(launches.settled(8));                         // B's session has its control connection
        assert(!launches.settled(8));                        // and letting go twice does no harm
        assert(last_session_gone(0, launches.held()));
    }

    // The mirror, when a client quits or is removed: only its own waiting launch is dropped. One that isn't the one
    // waiting any more (another client's was granted since) is not, and that one's hold stays.
    {
        LaunchReservations launches;
        launches.granted(8, "b");                            // B's launch is the one that waits now
        assert(!launches.waiting_for("a"));                  // A quits: there is nothing of A's to drop
        assert(!launches.settled(7));                        // and an id of A's from before lets go of nothing
        assert(launches.waiting_for("b") && !last_session_gone(0, launches.held()));
    }

    // A Quit while another device's launch is on its way (patch 0051). Device A quits while B's launch waits: A's own
    // sessions end, the app and the game stay. B never comes, its launch times out: nothing is left, and A's Quit acts as
    // it would have alone, once.
    {
        LaunchReservations launches;
        RememberedQuits quits;
        launches.granted(4, "b");
        quits.quit("a", 0, launches.held());  // /cancel from A: no slot left, B's launch holds
        assert(!quits.empty());
        // A look meanwhile: B's launch still holds.
        assert(quits.due(last_session_gone(0, launches.held())).empty());
        launches.settled(4);  // B's launch times out
        const auto due = quits.due(last_session_gone(0, launches.held()));
        assert(due == std::vector<std::string>{"a"});
        assert(quits.empty() && quits.due(true).empty());  // once
    }

    // B does come: its session takes a slot, and A's Quit is forgotten. Nothing closes when B's stream ends later.
    {
        RememberedQuits quits;
        quits.quit("a", 0, true);
        quits.arrived();  // B's ANNOUNCE
        assert(quits.empty() && quits.due(true).empty());
    }

    // Another device's session was there when A quit: the Quit alone wouldn't have ended anything, so it isn't
    // remembered, also when a launch was on its way too. Nor is a Quit that ended everything itself (its caller closes).
    {
        RememberedQuits quits;
        quits.quit("a", 1, true);
        quits.quit("a", 1, false);
        quits.quit("a", 0, false);
        quits.quit("", 0, true);
        assert(quits.empty());
    }

    // Two devices quit while B's launch waits: each is remembered once, and both act when it lapses, as the policy may let
    // only one of them close the game.
    {
        RememberedQuits quits;
        quits.quit("a", 0, true);
        quits.quit("c", 0, true);
        quits.quit("a", 0, true);
        assert((quits.due(true) == std::vector<std::string>{"a", "c"}));
    }
    return 0;
}
