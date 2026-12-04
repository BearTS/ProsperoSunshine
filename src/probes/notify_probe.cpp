// SPDX-License-Identifier: GPL-3.0-only
// Issue 71: times a notice in the stream. Posts the text in /data/prosperosunshine/probe_notify.txt through the call
// the host's ps_notify makes (src/platform/ps5/profile_seat.c), klogs when it posted, and exits. The text is the
// file's first line, UTF-8, with \n for a line break, cut at a character boundary to the length ps_notify allows. An
// optional second line "<count> <interval ms>" posts it again: count 1..20, interval 500..60000 ms.
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <thread>
extern "C" {
#include <ps5/klog.h>
}

namespace {
// The same request as profile_seat.c's notify_request: the text starts at byte 45.
struct NotifyRequest {
    char reserved[45];
    char message[3075];
};
static_assert(sizeof(NotifyRequest) == 3120, "as in profile_seat.c");
static_assert(offsetof(NotifyRequest, message) == 45, "as in profile_seat.c");
}  // namespace

extern "C" int sceKernelSendNotificationRequest(int, NotifyRequest *, size_t, int);

namespace {
// Turns \n into a line break and cuts the text to fit, at the start of a UTF-8 character.
size_t prepare(const char *line, char *out, size_t size) {
    const auto continuation = [](char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; };
    size_t n = 0;
    const char *p = line;
    for (; *p && *p != '\n' && *p != '\r' && n + 1 < size; ++p) {
        if (p[0] == '\\' && p[1] == 'n') {
            out[n++] = '\n';
            ++p;
        } else {
            out[n++] = *p;
        }
    }
    if (continuation(*p)) {  // cut inside a character: drop its first bytes too
        while (n && continuation(out[n - 1])) --n;
        if (n) --n;
    }
    out[n] = 0;
    return n;
}

long long clamp(long long v, long long lo, long long hi) { return v < lo ? lo : v > hi ? hi : v; }
}  // namespace

int main() {
    static char line[8192], second[128];
    FILE *file = std::fopen("/data/prosperosunshine/probe_notify.txt", "r");
    if (!file || !std::fgets(line, sizeof line, file)) {
        klog_printf("ProsperoSunshine: notify_probe no text in /data/prosperosunshine/probe_notify.txt\n");
        if (file) std::fclose(file);
        return 1;
    }
    long long count = 1, interval_ms = 0;
    if (std::fgets(second, sizeof second, file)) {
        char *end;
        count = std::strtoll(second, &end, 10);
        interval_ms = std::strtoll(end, nullptr, 10);
    }
    std::fclose(file);
    count = clamp(count, 1, 20);
    interval_ms = clamp(interval_ms, 500, 60000);

    NotifyRequest request;
    std::memset(&request, 0, sizeof request);
    const size_t length = prepare(line, request.message, sizeof request.message);
    klog_printf("ProsperoSunshine: notify_probe text bytes=%zu count=%lld interval_ms=%lld\n", length, count, interval_ms);
    for (long long i = 0; i < count; ++i) {
        if (i) std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
        const auto mono =
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        timespec wall{};
        clock_gettime(CLOCK_REALTIME, &wall);
        const int ret = sceKernelSendNotificationRequest(0, &request, sizeof request, 0);
        klog_printf("ProsperoSunshine: notify_probe posted %lld/%lld ret=0x%x mono_us=%lld unix_ms=%lld\n", i + 1, count,
                    static_cast<unsigned>(ret), static_cast<long long>(mono),
                    static_cast<long long>(wall.tv_sec) * 1000 + wall.tv_nsec / 1000000);
    }
    return 0;
}
