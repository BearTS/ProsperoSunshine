// SPDX-License-Identifier: GPL-3.0-only
// How each running stream's path did over the last minutes, for the small graph on the web page's Players view: the
// control connection's round-trip time and the client's requests for a new picture, one sample every kStep seconds, the
// last kKeep of them. The host feeds it every second (ControlServer::note_streams), so the graph is there when the page
// opens and doesn't depend on who looked before. Kept in memory only: it is gone with the stream.
// Portable (tests/link_trace_test.cpp).
#pragma once
#include <algorithm>
#include <cstddef>
#include <deque>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace prospero {

class LinkTrace {
public:
    static constexpr long long kStep = 2;     // seconds a sample covers
    static constexpr std::size_t kKeep = 150;  // five minutes

    // What a stream shows now: rtt_ms -1 while unknown, recoveries as STREAMS counts them (they only rise).
    struct Reading {
        int rtt_ms = -1;
        int recoveries = 0;
    };
    // One finished step: the worst round trip seen in it (-1 when none was known) and the requests that came in it.
    struct Sample {
        int rtt_ms = -1;
        int lost = 0;
        bool operator==(const Sample &) const = default;
    };

    // Every live stream by a key that tells one stream from the device's next (its certificate and start); now_s from any
    // steady clock, in seconds. A stream that is no longer named is forgotten.
    void observe(const std::map<std::string, Reading> &live, long long now_s) {
        const long long slot = now_s / kStep;
        for (auto it = streams_.begin(); it != streams_.end();) it = live.count(it->first) ? std::next(it) : streams_.erase(it);
        for (const auto &[key, reading] : live) {
            auto found = streams_.find(key);
            if (found == streams_.end()) {
                // The requests a stream starts with are its start's, not a loss on the path.
                found = streams_.emplace(key, Stream{}).first;
                found->second.slot = slot;
                found->second.recoveries = reading.recoveries;
            }
            Stream &stream = found->second;
            // A clock that went back starts the step anew rather than filling the graph.
            if (slot < stream.slot) stream.slot = slot;
            if (slot > stream.slot) {
                push(stream, stream.open);
                // Steps nobody looked in (the host was held up) have nothing to show; more than the graph holds are cut.
                const long long gaps = std::min<long long>(slot - stream.slot - 1, static_cast<long long>(kKeep));
                for (long long i = 0; i < gaps; ++i) push(stream, Sample{});
                stream.open = Sample{};
                stream.slot = slot;
            }
            stream.open.rtt_ms = std::max(stream.open.rtt_ms, reading.rtt_ms);
            if (reading.recoveries > stream.recoveries) stream.open.lost += reading.recoveries - stream.recoveries;
            stream.recoveries = reading.recoveries;
        }
    }

    // The finished steps of a stream, oldest first; empty for one that isn't known.
    std::vector<Sample> samples(const std::string &key) const {
        const auto found = streams_.find(key);
        if (found == streams_.end()) return {};
        return {found->second.samples.begin(), found->second.samples.end()};
    }

private:
    struct Stream {
        std::deque<Sample> samples;
        Sample open;  // the step being filled
        long long slot = 0;
        int recoveries = 0;
    };
    static void push(Stream &stream, const Sample &sample) {
        stream.samples.push_back(sample);
        if (stream.samples.size() > kKeep) stream.samples.pop_front();
    }
    std::map<std::string, Stream> streams_;
};

// "uuid=<uuid|-> internet=<0|1> step=<seconds> rtt=<n|->,... lost=<n>,...": the control socket's LINKS line after "OK ".
// rtt and lost have one value per step, oldest first, always as many of the one as of the other ("-" in rtt for a step
// without a known round trip), and both are "none" while there is no finished step yet. internet goes by the packet size
// the client asked for (frame_pacing.hpp, remote_packet_size): a guess, as Moonlight asks for small packets when it
// takes the host to be remote. lost counts the client's requests after a loss, for a new picture or to invalidate
// reference frames (patches 0015 and 0041).
inline std::string link_line(const std::string &uuid, bool internet, const std::vector<LinkTrace::Sample> &samples) {
    std::string rtt, lost;
    for (const auto &sample : samples) {
        if (!rtt.empty()) {
            rtt += ',';
            lost += ',';
        }
        rtt += sample.rtt_ms < 0 ? std::string("-") : std::to_string(sample.rtt_ms);
        lost += std::to_string(std::max(0, sample.lost));
    }
    const bool plain = !uuid.empty() && uuid.find_first_of(" \n\r") == std::string::npos;
    return "uuid=" + (plain ? uuid : std::string("-")) + " internet=" + (internet ? "1" : "0") + " step=" +
           std::to_string(LinkTrace::kStep) + " rtt=" + (rtt.empty() ? std::string("none") : rtt) + " lost=" +
           (lost.empty() ? std::string("none") : lost);
}

}  // namespace prospero
