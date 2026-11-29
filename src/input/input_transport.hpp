// SPDX-License-Identifier: GPL-3.0-only
// Whose packets an input takes. Sunshine keeps a client's input (its gamepads, what its keys and buttons hold) by the
// client's certificate, so a session of the same client that starts while the old one is still there takes the same
// input over. Two sessions then feed one input for a while, and a third thing may take it away altogether (its gamepads
// are destroyed when the client has no session left). The packets wait in a queue and are passed on by a worker task
// that hands itself on every 32 packets, and timers act later still (a held Select, key repeat, the keyboard's pad), so
// "later" work has to be told from the session it was for:
// - Each session is a transport. bind() makes one the input's own; from then on only its packets are queued, and what an
//   earlier one queued is dropped when its turn comes. Two transports never batch into one packet.
// - Every bind and every retirement starts a new epoch. A timer keeps the epoch it was started in and does nothing once
//   it is over (current()).
// - retire() ends it for good: nothing is queued, the worker finds nothing, also the one that handed itself on behind the
//   destruction, and so no packet can make a gamepad again.
// This is the queue Sunshine's input uses on the PS5 (patch 0047), not a model of it: tests/input_transport_test.cpp
// drives the same object. Portable.
#pragma once
#include <cstddef>
#include <cstdint>
#include <list>
#include <mutex>
#include <optional>
#include <utility>

namespace prospero {

// What trying to merge a later packet into an earlier one came to (Sunshine's batch_result_e, in its order).
enum class Batched { yes, no, stop };

template <class Transport, class Packet>
class TransportQueue {
public:
    enum class Push {
        dropped,   // not this input's transport, or the input was retired
        queued,    // a worker has the queue already
        schedule,  // queued, and the caller starts a worker
    };

    // The input is this transport's from now on.
    void bind(const Transport &transport) {
        std::lock_guard lock(mutex_);
        if (retired_) return;
        transport_ = transport;
        bound_ = true;
        ++epoch_;
    }

    // The input's gamepads were destroyed: it takes nothing any more.
    void retire() {
        std::lock_guard lock(mutex_);
        retired_ = true;
        bound_ = false;
        ++epoch_;
        packets_.clear();
        working_ = false;
    }

    // A packet from a session, on its control thread.
    Push push(Packet packet, const Transport &from) {
        std::lock_guard lock(mutex_);
        if (retired_ || !bound_ || !(from == transport_)) return Push::dropped;
        packets_.push_back({std::move(packet), epoch_});
        if (working_) return Push::queued;
        working_ = true;
        return Push::schedule;
    }

    // The worker's next packet, with the ones behind it that `batch(first, later)` merges into it; nothing when the queue
    // is empty, and then the worker is done (the next push starts a new one). Packets of an earlier transport are dropped
    // here, as they come to the front.
    template <class Batch>
    std::optional<Packet> pop(Batch &&batch) {
        std::lock_guard lock(mutex_);
        while (!packets_.empty() && packets_.front().epoch != epoch_) packets_.pop_front();
        if (packets_.empty()) {
            working_ = false;
            return std::nullopt;
        }
        Packet first = std::move(packets_.front().packet);
        packets_.pop_front();
        for (auto i = packets_.begin(); i != packets_.end();) {
            const Batched result = batch(first, i->packet);
            if (result == Batched::stop) break;
            i = result == Batched::yes ? packets_.erase(i) : std::next(i);
        }
        return first;
    }

    // After a worker's turn of packets: whether it hands itself on (there is more), or is done.
    bool hand_on() {
        std::lock_guard lock(mutex_);
        while (!packets_.empty() && packets_.front().epoch != epoch_) packets_.pop_front();
        if (packets_.empty()) working_ = false;
        return working_;
    }

    // The epoch work is started in, and whether it still is the input's.
    std::uint64_t epoch() const {
        std::lock_guard lock(mutex_);
        return epoch_;
    }
    bool current(std::uint64_t epoch) const {
        std::lock_guard lock(mutex_);
        return !retired_ && epoch == epoch_;
    }
    bool retired() const {
        std::lock_guard lock(mutex_);
        return retired_;
    }
    std::size_t size() const {
        std::lock_guard lock(mutex_);
        return packets_.size();
    }

private:
    struct Entry {
        Packet packet;
        std::uint64_t epoch;
    };
    mutable std::mutex mutex_;
    std::list<Entry> packets_;
    Transport transport_{};
    std::uint64_t epoch_ = 0;
    bool bound_ = false;
    bool retired_ = false;
    bool working_ = false;  // a worker task has the queue
};

}  // namespace prospero
