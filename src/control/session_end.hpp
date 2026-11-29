// SPDX-License-Identifier: GPL-3.0-only
// What goes with a stream session that ends, decided apart from Sunshine's code so that the tests can run it (Sunshine
// patches 0045, 0046, 0048 and 0051 ask here; tests/session_end_test.cpp).
//
// Sunshine keeps a client's input, with its gamepads, by the client's certificate, so that a session that resumes gets
// its gamepads back. Three things end at different times: a session (its slot in the RTSP server), a client's input, and
// the session app with every kept input once nobody is left. A slot is there from ANNOUNCE on, before its session has
// its input and before it runs, so "which slots are left" also counts a session that is being set up:
// - A client's input goes when none of its slots is left. While one is, it stays: the new session may have taken the
//   kept input over already (same certificate), and removing it would take its gamepads off the console.
// - The session app and every kept input go when no slot is left at all.
// - A session that ends resets its input (releases what was held) only while the input is still its own: a session of
//   the same client that came after it took the input over, and its buttons must not be let go.
// - A launch a client was granted before it was removed (UNPAIR) may not start a session any more; one granted after it
//   was paired again may.
// Portable.
#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace prospero {

// Whether the client with this certificate has no session left. `slots`: the certificate of every session still in a
// slot, running or being set up. A session without a certificate keeps nothing by certificate, so it never says yes.
inline bool client_gone(std::string_view cert, const std::vector<std::string> &slots) {
    if (cert.empty()) return false;
    for (const std::string &other : slots)
        if (other == cert) return false;
    return true;
}

// Whether nobody is left: the session app ends and every kept input goes. `reserved`: a launch is being answered, or was
// granted and waits for its client (LaunchReservations); the app it is for must not be marked stopped under it.
inline bool last_session_gone(std::size_t slots, bool reserved = false) { return slots == 0 && !reserved; }

// The launches that are on their way to a session. Between a /launch or /resume and the slot its session gets at ANNOUNCE
// there is no session to see, and the last stream ending in that time marked the app stopped under the one about to
// start: the client then streamed an app the host no longer knew as running. Two stretches are covered:
// - while the request is answered (enter, leave): from before it looks whether an app runs until it has raised its
//   launch or given up, so that the look and the raise are one step for whoever ends the last session meanwhile;
// - while the raised launch waits for its client (granted, settled): until its session has its control connection (it
//   has a slot long before), or it times out, or its client quits or is removed.
// A reservation that is let go is followed by a look at what is left (the RTSP server's end_sessions with nothing to
// end): if that was all there was, the app ends then. The RTSP server keeps one of these under the lock of its slots,
// and takes the waiting launch out of its queue under that lock too.
// A waiting launch is let go by its id, never by "whatever waits": the end of one launch (its timeout, its session's
// control connection, its client's quit) may come after the next one was granted, and must not let go of that one's hold.
class LaunchReservations {
public:
    void enter() { ++answering_; }
    void leave() {
        if (answering_ > 0) --answering_;
    }
    void granted(std::uint32_t id, std::string cert) {
        waiting_ = true;
        id_ = id;
        cert_ = std::move(cert);
    }
    // The launch with this id no longer waits. Whether it was the one that did: another launch's hold stays.
    bool settled(std::uint32_t id) {
        if (!waiting_ || id_ != id) return false;
        waiting_ = false;
        cert_.clear();
        return true;
    }
    bool held() const { return answering_ > 0 || waiting_; }
    // Whether the launch that waits is this client's: its quit and its removal drop it.
    bool waiting_for(std::string_view cert) const { return waiting_ && !cert.empty() && cert_ == cert; }

private:
    int answering_ = 0;
    bool waiting_ = false;
    std::uint32_t id_ = 0;
    std::string cert_;
};

// The Quits a launch of another client kept from ending the app (Sunshine patch 0051). /cancel from a device while
// another device's launch is on its way to a session ends only the quitting device's own sessions: the app, and the
// game, are kept for the device about to come. If it comes (a session takes a slot), the Quit is forgotten and nothing
// more happens. If its launch goes without a session instead (it times out, its request is refused, its device quits
// or is removed) and nothing is left, the host does what the Quit would have done alone: the app ends, and with
// close_game_on_quit the game closes where the policy lets the quitting device close it. Only a Quit that a launch alone
// kept is remembered: with another device's session there, the Quit alone wouldn't have ended anything either. The RTSP
// server keeps one of these under the lock of its slots.
class RememberedQuits {
public:
    // A client quit. `slots` and `launch_held`: what was left once its own sessions and its own launch had gone.
    void quit(const std::string &cert, std::size_t slots, bool launch_held) {
        if (cert.empty() || slots != 0 || !launch_held) return;
        for (const std::string &known : certs_)
            if (known == cert) return;
        certs_.push_back(cert);
    }
    // A session took a slot: the device the app was kept for came.
    void arrived() { certs_.clear(); }
    // The look at what is left (end_sessions): when nothing is (`last`), the remembered Quits act now, once each.
    std::vector<std::string> due(bool last) {
        if (!last) return {};
        std::vector<std::string> due;
        due.swap(certs_);
        return due;
    }
    bool empty() const { return certs_.empty(); }

private:
    std::vector<std::string> certs_;
};

// Whether an ending session may reset its input. `input_transport` is what the input answers to now (its feedback
// queue), `session_transport` what the ending session gave it. A session that never set one (it never ran) resets
// nothing.
template <class Transport>
bool resets_input(const Transport &input_transport, const Transport &session_transport) {
    return static_cast<bool>(session_transport) && input_transport == session_transport;
}

// The clients removed lately, and when: a launch raised up to then is refused.
class Revocations {
public:
    using clock = std::chrono::steady_clock;
    // Long enough for any launch granted before: one waits 10 s for its client, and a handshake doesn't take minutes.
    static constexpr std::chrono::minutes keep{10};
    // A request that passed the pairing check just before the removal raises its launch a moment after it: that one is
    // refused too. Pairing the device again takes a PIN, which takes longer.
    static constexpr std::chrono::seconds settle{5};

    void revoke(const std::string &cert, clock::time_point now) {
        for (auto it = at_.begin(); it != at_.end();) it = now - it->second > keep ? at_.erase(it) : std::next(it);
        if (!cert.empty()) at_[cert] = now;
    }

    // raised: when the launch was granted; unset counts as before any removal.
    bool refused(const std::string &cert, clock::time_point raised) const {
        const auto it = at_.find(cert);
        return it != at_.end() && raised <= it->second + settle;
    }

    std::size_t size() const { return at_.size(); }

private:
    std::map<std::string, clock::time_point> at_;
};

}  // namespace prospero
