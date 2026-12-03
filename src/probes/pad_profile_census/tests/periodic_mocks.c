#include "probe_core.h"
#include <stdlib.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>
static unsigned sample;
int ps_console_users(ps_console_user *users, int max)
{
    if (getenv("PROBE_TEST_FAULT")) raise(SIGSEGV);
    if (getenv("PROBE_TEST_BLOCK")) for (;;) sleep(1);
    if (max < 2) return -1;
    users[0].id = 0x123; strcpy(users[0].name, "Test signed in");
    users[1].id = 0x456; strcpy(users[1].name, "Test signed out");
    return 2;
}
int ps_user_service_ready(void) { return 0; }
int sceUserServiceGetLoginUserIdList(int32_t *ids)
{
    if (getenv("PROBE_TEST_LOGIN_FAIL")) return -1;
    ids[0] = 0x123;
    return 0;
}
int mbus_owner_prepare(FILE *out) { fputs("mock_mbus_prepare\n", out); return 0; }
int mbus_discover_controllers(FILE *out, controller_snapshot *s)
{
    (void)out;
    if (getenv("PROBE_TEST_DISCOVERY_BLOCK")) for (;;) sleep(1);
    memset(s, 0, sizeof *s);
    ++sample;
    if (sample < 3) {
        s->count = 1;
        s->records[0].device = 42;
        s->records[0].owner_at_enumeration = sample == 1 ? 0x123 : 0x456;
    }
    return 0;
}
int mbus_owner_query(uint64_t device, uint32_t *owner)
{
    (void)device;
    if (getenv("PROBE_TEST_QUERY_BLOCK")) for (;;) sleep(1);
    *owner = sample == 1 ? 0x123 : 0x456;
    return 0;
}
