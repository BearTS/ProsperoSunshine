#include "probe_core.h"
#include "mbus_owner_readonly.h"
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static unsigned enumeration_calls, lookup_calls, init_calls;
static int setup_error, enumeration_error, lookup_error, supplied_count, bad_type;
static uint64_t devices[DISCOVERY_CAPACITY];
static uint32_t owners[DISCOVERY_CAPACITY], fresh_owners[DISCOVERY_CAPACITY];
static int mock_init(uint64_t a, uint64_t b)
{ assert(!a && !b); ++init_calls; return setup_error; }
static int mock_info(uint64_t id, void *out, uint32_t size)
{
    assert(size == 256); ++lookup_calls;
    memset(out, 0, size);
    for (int i = 0; i < supplied_count; ++i)
        if (devices[i] == id) { memcpy((char *)out + 0xc8, &fresh_owners[i], 4); return lookup_error; }
    return -ENOENT;
}
static int mock_enumerate(const void *condition, int32_t flags, void *out,
                          int32_t capacity, int32_t *a, int32_t *b, uint32_t size)
{
    unsigned char expected[256] = {0};
    memset(expected, 0xff, 16);
    uint32_t type = 1, none = UINT32_MAX;
    memcpy(expected + 0xc8, &none, 4);
    uint32_t selected_type;
    memcpy(&selected_type, (const char *)condition + 8, 4);
    if (selected_type != UINT32_MAX) memcpy(expected + 8, &type, 4);
    assert(!memcmp(condition, expected, 256));
    assert(!flags && capacity == 16 && size == 256 && a && b);
    ++enumeration_calls;
    *a = 123; *b = 456; /* Must remain uninterpreted. */
    if (enumeration_error) return enumeration_error;
    for (int i = 0; i < supplied_count && i < capacity; ++i) {
        unsigned char *record = (unsigned char *)out + i * 256;
        uint32_t record_type = bad_type ? 13 : 1;
        memcpy(record, &devices[i], 8); memcpy(record + 8, &record_type, 4);
        memcpy(record + 0xc8, &owners[i], 4);
    }
    return supplied_count;
}
int kernel_dynlib_handle(int pid, const char *name, uint32_t *module)
{ assert(pid == -1 && !strcmp(name, "libSceMbus.sprx")); *module = 3; return 0; }
intptr_t kernel_dynlib_resolve(int pid, uint32_t module, const char *nid)
{
    assert(pid == -1 && module == 3);
    if (!strcmp(nid, "wRPXMGtkOq0")) return (intptr_t)mock_init;
    if (!strcmp(nid, "RsKVKhSWt28")) return (intptr_t)mock_info;
    if (!strcmp(nid, "KRL-S9qBqXw")) return (intptr_t)mock_enumerate;
    assert(!"Unexpected native symbol"); return 0;
}
int sceKernelLoadStartModule(const char *p, size_t n, const void *a, uint32_t f, void *o, int *r)
{ (void)p;(void)n;(void)a;(void)f;(void)o;(void)r; assert(!"Unexpected module load"); return -1; }
static char output[20000];
static void run_report(void)
{
    const ps_console_user profiles[] = {{0x123, "First"}, {0x456, "Second"}};
    FILE *f = tmpfile(); assert(f);
    (void)controller_report(f, profiles, 2, mbus_discover_controllers, mbus_owner_query);
    rewind(f); size_t n = fread(output, 1, sizeof output - 1, f); output[n] = 0; fclose(f);
    assert(!strstr(output, "orphan=yes") && !strstr(output, "orphan=no"));
}
int main(void)
{
    FILE *setup = tmpfile(); assert(setup);
    controller_snapshot snapshot;
    assert(mbus_discover_controllers(setup, &snapshot) == -EINVAL);
    setup_error = -1;
    assert(mbus_owner_prepare(setup) == -1 && enumeration_calls == 0);
    setup_error = 0;
    assert(mbus_owner_prepare(setup) == 0 && init_calls == 2);
    supplied_count = 2; devices[0] = 101; devices[1] = 202;
    owners[0] = fresh_owners[0] = 0x123; owners[1] = fresh_owners[1] = 0x456;
    run_report();
    assert(enumeration_calls == 2 && lookup_calls == 2);
    assert(strstr(output, "profile=0x00000123 controllers=1"));
    assert(strstr(output, "profile=0x00000456 controllers=1"));
    // Reassignment is discovered by a fresh enumeration, not cached IDs/owners.
    owners[0] = fresh_owners[0] = 0x456;
    run_report();
    assert(strstr(output, "profile=0x00000123 controllers=0"));
    assert(strstr(output, "profile=0x00000456 controllers=2"));
    // Removal drops the previous record; no owner cache survives a sample.
    supplied_count = 0; run_report();
    assert(strstr(output, "records=0") && !strstr(output, "reported_owner="));
    supplied_count = 1; fresh_owners[0] = 0x123; run_report();
    assert(strstr(output, "association=changing"));
    assert(strstr(output, "profile=0x00000123 controllers=unknown"));
    fresh_owners[0] = owners[0]; lookup_error = -1; run_report();
    assert(strstr(output, "association=unknown") && !strstr(output, "reported_owner="));
    lookup_error = 0; enumeration_error = -1; run_report();
    assert(strstr(output, "reason=discovery_failed") && !strstr(output, "controllers=0"));
    enumeration_error = 0; bad_type = 1; run_report();
    assert(strstr(output, "reason=discovery_failed"));
    bad_type = 0; supplied_count = 2; devices[1] = devices[0]; run_report();
    assert(strstr(output, "invalid_or_duplicate_id") && strstr(output, "snapshot=partial"));
    supplied_count = 16;
    for (int i = 0; i < 16; ++i) { devices[i] = 1000 + i; owners[i] = fresh_owners[i] = 0x123; }
    run_report(); assert(strstr(output, "controllers=unknown observed_associations=16"));
    supplied_count = 17; run_report(); assert(strstr(output, "reason=discovery_failed"));
    unsigned char code[0xe5] = {0};
    const unsigned char prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x81,0xec,0x18,0x11,0,0};
    const unsigned char check[] = {0x81,0x7d,0x10,0,1,0,0};
    memcpy(code,prefix,sizeof prefix);memcpy(code+0xde,check,sizeof check);
    assert(mbus_discovery_abi_matches(code)); code[0xe2] ^= 1;
    assert(!mbus_discovery_abi_matches(code) && !mbus_discovery_abi_matches(NULL));
    fclose(setup);
    puts("PASS: autonomous discovery, reassignment, removal, unknown on errors, capacity, type checks and ABI guard.");
}
