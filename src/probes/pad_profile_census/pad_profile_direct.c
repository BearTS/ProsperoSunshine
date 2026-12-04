// SPDX-License-Identifier: GPL-3.0-only
// Periodic read-only observations; never consumes system logs.
#include "probe_core.h"
#include "mbus_owner_readonly.h"
#include "user_service.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
int sceUserServiceGetLoginUserIdList(int32_t *);
#ifdef PROBE_NATIVE_TEST
#define INTERVAL_SECONDS 1
#define DURATION_SECONDS 3
#define REPORT_PREFIX "./pad-profile-autonomous-test"
#else
#define INTERVAL_SECONDS 30
#define DURATION_SECONDS 300
#define REPORT_PREFIX "/data/pad-profile-autonomous"
#endif
static struct timespec started;
static FILE *report;
static int report_fd = -1;
static void fatal_signal(int signal_number)
{
    const char segv[] = "\nfatal signal=SIGSEGV action=process_exit\n";
    const char bus[] = "\nfatal signal=SIGBUS action=process_exit\n";
    if (report_fd >= 0) {
        if (signal_number == SIGSEGV) (void)write(report_fd, segv, sizeof segv - 1);
        else (void)write(report_fd, bus, sizeof bus - 1);
    }
    _exit(128 + signal_number);
}
static int64_t elapsed_ns(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) _exit(1);
    return (int64_t)(now.tv_sec - started.tv_sec) * 1000000000 + now.tv_nsec - started.tv_nsec;
}
static void wait_until(unsigned seconds)
{
    for (;;) {
        int64_t remaining = (int64_t)seconds * 1000000000 - elapsed_ns();
        if (remaining <= 0) return;
        struct timespec delay = {(time_t)(remaining / 1000000000), (long)(remaining % 1000000000)};
        if (nanosleep(&delay, NULL) && errno != EINTR) _exit(1);
    }
}
static void report_login(const ps_console_user *users, int count)
{
    int32_t logged_in[32];
    for (unsigned i = 0; i < 32; ++i) logged_in[i] = -1;
    fprintf(report, "stage=before_login_query\n");
    int rc = ps_user_service_ready();
    if (!rc) rc = sceUserServiceGetLoginUserIdList(logged_in);
    fprintf(report, "stage=after_login_query rc=0x%08" PRIx32 "\n", (uint32_t)rc);
    for (int i = 0; i < count; ++i) {
        int found = 0;
        for (unsigned j = 0; !rc && j < 32; ++j)
            if ((uint32_t)logged_in[j] == users[i].id) found = 1;
        fprintf(report, "profile=0x%08" PRIx32 " name=\"%.63s\" logged_in=%s\n",
                users[i].id, users[i].name, rc ? "unknown" : found ? "yes" : "no");
    }
    for (unsigned j = 0; !rc && j < 32; ++j) {
        uint32_t id = (uint32_t)logged_in[j];
        if (!id || id == UINT32_MAX) continue;
        int listed = 0;
        for (int i = 0; i < count; ++i) if (users[i].id == id) listed = 1;
        if (!listed) fprintf(report, "profile=0x%08" PRIx32 " listed=no logged_in=yes\n", id);
    }
}
static void *observe(void *unused)
{
    (void)unused;
    fprintf(report, "stage=observer_thread_entered\n");
    int mbus_attempted = 0, mbus_rc = -1;
    for (unsigned slot = 0; slot < DURATION_SECONDS; slot += INTERVAL_SECONDS) {
        wait_until(slot);
        int64_t elapsed = elapsed_ns();
        if (elapsed >= (int64_t)DURATION_SECONDS * 1000000000) break;
        if (elapsed >= (int64_t)(slot + INTERVAL_SECONDS) * 1000000000) {
            fprintf(report, "sample_skipped scheduled_s=%u reason=previous_query_delayed\n", slot);
            continue;
        }
        fprintf(report, "sample_begin scheduled_s=%u elapsed_ms=%" PRId64 " unix_time=%lld\n",
                slot, elapsed / 1000000, (long long)time(NULL));
        ps_console_user users[PROBE_MAX_PROFILES] = {0};
        fprintf(report, "stage=before_profile_enumeration\n");
        int count = ps_console_users(users, PROBE_MAX_PROFILES);
        fprintf(report, "stage=after_profile_enumeration result=%d\n", count);
        if (count < 0 || count > PROBE_MAX_PROFILES) {
            fprintf(report, "inventory=unknown reason=profile_enumeration_failed\n");
            count = 0;
        }
        report_login(users, count);
        if (!mbus_attempted) {
            mbus_attempted = 1;
            fprintf(report, "stage=before_mbus_prepare\n");
            mbus_rc = mbus_owner_prepare(report);
            fprintf(report, "stage=after_mbus_prepare rc=0x%08" PRIx32 "\n", (uint32_t)mbus_rc);
        }
        if (mbus_rc) {
            fprintf(report, "controllers=unknown reason=mbus_setup_failed rc=0x%08" PRIx32 "\n", (uint32_t)mbus_rc);
        } else {
            fprintf(report, "stage=before_controller_report\n");
            int rc = controller_report(report, users, count, mbus_discover_controllers, mbus_owner_query);
            fprintf(report, "controller_report_result=%d\n", rc);
        }
        fprintf(report, "sample_end scheduled_s=%u elapsed_ms=%" PRId64 "\n", slot, elapsed_ns() / 1000000);
        if (ferror(report)) _exit(1);
    }
    fprintf(report, "stage=observer_thread_finished\n");
    return NULL;
}
int main(void)
{
    if (clock_gettime(CLOCK_MONOTONIC, &started)) return 1;
    char path[160];
    snprintf(path, sizeof path, REPORT_PREFIX "-%lld-%ld.txt", (long long)time(NULL), (long)getpid());
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_APPEND, 0600);
    if (fd < 0) return 1;
    report_fd = fd;
    report = fdopen(fd, "w");
    if (!report) { close(fd); return 1; }
    setvbuf(report, NULL, _IOLBF, 4096);
    fprintf(report, "pad_profile_direct version=3.2 pid=%ld interval_s=%d duration_s=%d mode=autonomous_mbus_type1\n", (long)getpid(), INTERVAL_SECONDS, DURATION_SECONDS);
    struct sigaction action = {0};
    action.sa_handler = fatal_signal;
    sigemptyset(&action.sa_mask);
    fprintf(report, "stage=before_signal_handlers\n");
    if (sigaction(SIGSEGV, &action, NULL) || sigaction(SIGBUS, &action, NULL)) {
        fprintf(report, "stop reason=signal_handler_setup_failed errno=%d\n", errno);
        fclose(report);
        return 1;
    }
    fprintf(report, "stage=after_signal_handlers\n");
    pthread_t worker;
    fprintf(report, "stage=before_observer_create\n");
    int rc = pthread_create(&worker, NULL, observe, NULL);
    fprintf(report, "stage=after_observer_create rc=%d\n", rc);
    if (rc) { fprintf(report, "stop reason=worker_create_failed rc=%d\n", rc); fclose(report); return 1; }
    // Independent deadline keeper: never join an observer blocked in a native call
    // and never take its FILE lock at shutdown. _exit terminates all our threads.
    for (unsigned checkpoint = INTERVAL_SECONDS; checkpoint <= DURATION_SECONDS; checkpoint += INTERVAL_SECONDS) {
        wait_until(checkpoint);
        char heartbeat[128];
        int length = snprintf(heartbeat, sizeof heartbeat, "\nwatchdog elapsed_ms=%" PRId64 " deadline_s=%d\n",
                              elapsed_ns() / 1000000, DURATION_SECONDS);
        if (length > 0 && (size_t)length < sizeof heartbeat) (void)write(fd, heartbeat, (size_t)length);
    }
    const char end[] = "\nstop reason=duration_limit action=process_exit\n";
    (void)write(fd, end, sizeof end - 1);
    _exit(0);
}
