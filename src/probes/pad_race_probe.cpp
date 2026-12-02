// SPDX-License-Identifier: GPL-3.0-only
// What the login manager does with "Who's using this controller?" when the controller it would ask about goes again:
// before the question is up, and while it is. The host seats a new pad in its profile at once, and when that bind comes
// too late the login manager has already decided to ask (input_seats_ps5.cpp, profile_seat.h). Taking the pad off again
// right then only helps if the question goes with it.
// Adds a pad without a user, which the login manager asks about, keeps it for a while and removes it, once per number in
// /data/prosperosunshine/pad_race_probe.txt (milliseconds; default "8 40 150 1500"), with 4 s in between. Presses
// nothing, so it can't answer the question. The kernel log has the login manager's side ("#LOGIN MGR#", "[LoginMgr]").
#include "platform/ps5/pad.h"
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <thread>
#include <vector>
extern "C" {
#include <ps5/klog.h>
}

int main() {
    using namespace std::chrono;
    std::vector<int> holds;
    {
        std::ifstream in("/data/prosperosunshine/pad_race_probe.txt");
        for (int ms = 0; in >> ms;)
            if (ms > 0 && ms <= 10000 && holds.size() < 8) holds.push_back(ms);
    }
    if (holds.empty()) holds = {8, 40, 150, 1500};
    int failed = 0;
    for (std::size_t round = 0; round < holds.size(); ++round) {
        const int hold = holds[round];
        ps_pad *pad = nullptr;
        const auto start = steady_clock::now();
        const int open_rc = ps_pad_open(PS_PAD_NO_USER, &pad);
        const auto added = steady_clock::now();
        if (open_rc) {
            klog_printf("ProsperoSunshine: pad_race round=%zu hold=%d open_rc=%d\n", round, hold, open_rc);
            ++failed;
            continue;
        }
        klog_printf("ProsperoSunshine: pad_race round=%zu hold=%d added device=%#llx after %lld us\n", round, hold,
                    static_cast<unsigned long long>(ps_pad_device_id(pad)),
                    static_cast<long long>(duration_cast<microseconds>(added - start).count()));
        std::this_thread::sleep_until(added + milliseconds(hold));
        const auto before = steady_clock::now();
        const int close_rc = ps_pad_close(pad);
        klog_printf("ProsperoSunshine: pad_race round=%zu hold=%d removed after %lld us close_rc=%d\n", round, hold,
                    static_cast<long long>(duration_cast<microseconds>(before - added).count()), close_rc);
        failed += close_rc != 0;
        std::this_thread::sleep_for(4s);
    }
    klog_printf("ProsperoSunshine: pad_race done rounds=%zu failed=%d\n", holds.size(), failed);
    return failed ? 1 : 0;
}
