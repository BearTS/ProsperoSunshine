// SPDX-License-Identifier: GPL-3.0-only
// Issue 71: can a payload read the state of a controller it didn't add, and does reading take anything from the game?
// Calls the titles' read ioctl on /dev/hid ten times a second for 60 s with the handle in
// /data/prosperosunshine/probe_handle and klogs what comes back. Read only towards the device: it opens /dev/hid
// read-only, makes no other ioctl, and adds, binds, removes or writes nothing. Stops early once the same error comes
// back 20 times in a row. Run it like pad_output_probe (docs/re/pad-output.md, "Messung nachstellen").
//
// The call, as read from libScePad on 13.00 (scePadRead and scePadReadState both make it, docs/re/pad-input.md):
// ioctl 0xC0484851 (in and out, 0x48 bytes) with
//   +0x00 u8  op 6
//   +0x04 u32 the handle
//   +0x08 u32 how many records fit: titles pass 0x40 while motion is on (the default), scePadReadState otherwise 1
//   +0x0C u32 0
//   +0x10 u32 0 on scePadRead's plain path, which scePadReadState takes too. scePadRead sends 4 instead for a title
//             built with SDK 6.50 or newer when a flag of its slot is set, and 5 when its caller asks for mode 2; other exports
//             send 2 or 3. What these modes change is not known; this probe sends 0
//   +0x20 u64 pointer to a u32 the kernel fills: titles treat 0 as "not connected" and reset their slot when it changes
//   +0x28 u64 pointer to a u32 the kernel fills: non-zero means the motion floats are ready to use
//   +0x40 u64 pointer to the records, 0xE0 bytes each; the titles' buffer holds 0x40 of them
// The return value is the number of records written. libScePad leaves +0x14..+0x1F and +0x30..+0x3F unset; here
// they are 0. A record starts as the virtual pad's state block (docs/re/pad-input.md, "Der Zustandsblock"): u64
// timestamp at 0x00, buttons u32 at 0x0C, sticks lx ly rx ry at 0x10, L2 and R2 at 0x14 and 0x15, the touch set number
// at 0x17. The titles also read byte 0x08 (non-zero for a valid record) and bit 1 of byte 0x0B (a flag they add to
// the buttons as 0x40000000).
//
// Guesses, to be settled by running it:
// - The handle. Titles pass what their own open ioctl on /dev/hid returned (scePadOpen), which this probe must not
//   call. Whether the device handle from ps5_status (the tools' pad) or a host pad's handle is accepted in its place is
//   not known: an error, no records or a 0 in the first output say only that this handle doesn't work.
// - The order of the records (oldest first is assumed) and whether a read takes them away from the game: if the kernel
//   keeps one queue per device, every record read here is missing in the title. Each press must then show both in this
//   log and on the screen. The heartbeat counts the calls that got a record back that an earlier call already had
//   (by its timestamp): if there are such calls, reading doesn't take records. A title in front may read with another
//   mode than 0, so a run without lost presses here says less for a game than for the home screen.
// - The record size of 0xE0 is from 13.00. The buffer holds far more than 0x40 records in case another firmware's are
//   larger.
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <thread>
#include <unistd.h>
extern "C" {
#include <ps5/klog.h>
}

namespace {
constexpr unsigned long ioctl_read = 0xC0484851UL;
constexpr uint32_t records_asked = 0x40;
constexpr size_t record_size = 0xE0;
constexpr size_t buffer_size = 64 * 1024;

struct ReadRequest {
    uint8_t op, pad0[3];
    uint32_t handle, count, zero, mode, pad14;
    uint64_t pad18, connection, motion, pad30, pad38, records;
};
static_assert(sizeof(ReadRequest) == 0x48, "the size is part of the ioctl number");
static_assert(offsetof(ReadRequest, handle) == 0x04 && offsetof(ReadRequest, count) == 0x08 &&
                  offsetof(ReadRequest, mode) == 0x10 && offsetof(ReadRequest, connection) == 0x20 &&
                  offsetof(ReadRequest, motion) == 0x28 && offsetof(ReadRequest, records) == 0x40,
              "layout read from libScePad");
static_assert(records_asked * record_size <= buffer_size, "room for every record asked for");

alignas(16) uint8_t records[buffer_size];

struct State {
    uint32_t buttons;
    uint8_t sticks[4], l2, r2, valid, flags;
    bool operator!=(const State &o) const { return std::memcmp(this, &o, sizeof *this) != 0; }
};

State decode(const uint8_t *record) {
    State s{};
    std::memcpy(&s.buttons, record + 0x0C, sizeof s.buttons);
    std::memcpy(s.sticks, record + 0x10, sizeof s.sticks);
    s.l2 = record[0x14];
    s.r2 = record[0x15];
    s.valid = record[0x08];
    s.flags = record[0x0B];
    return s;
}

uint64_t timestamp(const uint8_t *record) {
    uint64_t t;
    std::memcpy(&t, record, sizeof t);
    return t;
}

int read_records(int fd, uint32_t handle, uint32_t &connection, uint32_t &motion) {
    connection = motion = 0;
    std::memset(records, 0, sizeof records);
    const auto ptr = [](void *p) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(p)); };
    ReadRequest request{};
    request.op = 6;
    request.handle = handle;
    request.count = records_asked;
    request.connection = ptr(&connection);
    request.motion = ptr(&motion);
    request.records = ptr(records);
    return ioctl(fd, ioctl_read, &request);
}

void log_record(int call, int index, int count, const uint8_t *record) {
    const State s = decode(record);
    char hex[2 * 0x18 + 1] = {};
    for (size_t i = 0; i < 0x18; ++i) std::snprintf(hex + 2 * i, 3, "%02x", record[i]);
    klog_printf("ProsperoSunshine: pad_read call=%d rec=%d/%d ts=%llu buttons=0x%08x sticks=%u,%u,%u,%u l2=%u r2=%u "
                "valid=%u flags=0x%02x head=%s\n",
                call, index, count, static_cast<unsigned long long>(timestamp(record)), s.buttons, s.sticks[0], s.sticks[1],
                s.sticks[2], s.sticks[3], s.l2, s.r2, s.valid, s.flags, hex);
}
}  // namespace

int main() {
    using namespace std::chrono_literals;
    int handle = -1;
    if (FILE *file = std::fopen("/data/prosperosunshine/probe_handle", "r")) {
        if (std::fscanf(file, "%d", &handle) != 1) handle = -1;
        std::fclose(file);
    }
    klog_printf("ProsperoSunshine: pad_read start handle=%d\n", handle);
    if (handle <= 0) {
        klog_printf("ProsperoSunshine: pad_read no handle in /data/prosperosunshine/probe_handle, nothing read\n");
        return 1;
    }
    const int fd = open("/dev/hid", O_RDONLY);
    klog_printf("ProsperoSunshine: pad_read fd=%d errno=%d\n", fd, fd < 0 ? errno : 0);
    if (fd < 0) return 1;

    State last{};
    bool seen = false;
    int last_error = 0, same_errors = 0, calls = 0, ok_calls = 0, empty_calls = 0;
    long records_read = 0;
    uint32_t last_connection = 0, last_motion = 0;
    // Timestamps: the newest seen so far, the last batch's first and last, the calls that returned an old record again.
    uint64_t newest_ts = 0, batch_first = 0, batch_last = 0;
    int repeat_calls = 0;
    const auto start = std::chrono::steady_clock::now();
    auto next_beat = start;
    while (std::chrono::steady_clock::now() < start + 60s) {
        uint32_t connection, motion;
        const int ret = read_records(fd, static_cast<uint32_t>(handle), connection, motion);
        const int error = ret < 0 ? errno : 0;
        ++calls;
        if (ret < 0) {
            same_errors = error == last_error ? same_errors + 1 : 1;
            if (same_errors == 1) klog_printf("ProsperoSunshine: pad_read call=%d ret=%d errno=%d\n", calls, ret, error);
        } else {
            same_errors = 0;
            ++ok_calls;
            const int count = ret > static_cast<int>(records_asked) ? static_cast<int>(records_asked) : ret;
            if (!count) ++empty_calls;
            records_read += count;
            if (connection != last_connection || motion != last_motion) {
                klog_printf("ProsperoSunshine: pad_read call=%d ret=%d connection=%u motion=%u\n", calls, ret, connection, motion);
                last_connection = connection;
                last_motion = motion;
            }
            if (count) {
                batch_first = timestamp(records);
                batch_last = timestamp(records + static_cast<size_t>(count - 1) * record_size);
                if (newest_ts && batch_first <= newest_ts) ++repeat_calls;
                for (int i = 0; i < count; ++i) {
                    const uint64_t t = timestamp(records + static_cast<size_t>(i) * record_size);
                    if (t > newest_ts) newest_ts = t;
                }
            }
            // Every record whose state differs from the one logged before it, so a tap between two calls shows too.
            for (int i = 0; i < count; ++i) {
                const uint8_t *record = records + static_cast<size_t>(i) * record_size;
                const State s = decode(record);
                if (!seen || s != last) log_record(calls, i, count, record);
                seen = true;
                last = s;
            }
        }
        last_error = error;
        const auto now = std::chrono::steady_clock::now();
        if (now >= next_beat) {
            klog_printf("ProsperoSunshine: pad_read beat t=%llds calls=%d ok=%d empty=%d records=%ld repeats=%d ret=%d errno=%d "
                        "connection=%u motion=%u ts=%llu..%llu\n",
                        static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(now - start).count()), calls,
                        ok_calls, empty_calls, records_read, repeat_calls, ret, error, connection, motion,
                        static_cast<unsigned long long>(batch_first), static_cast<unsigned long long>(batch_last));
            next_beat = now + 5s;
        }
        if (same_errors >= 20) {
            klog_printf("ProsperoSunshine: pad_read stops: errno=%d 20 times in a row\n", error);
            break;
        }
        std::this_thread::sleep_for(100ms);
    }
    close(fd);
    klog_printf("ProsperoSunshine: pad_read done calls=%d ok=%d empty=%d records=%ld repeats=%d\n", calls, ok_calls, empty_calls,
                records_read, repeat_calls);
    return 0;
}
