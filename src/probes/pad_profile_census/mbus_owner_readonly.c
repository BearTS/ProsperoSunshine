// SPDX-License-Identifier: GPL-3.0-only
// New isolated backend. ABI facts from pre-incident ProsperoSunshine
// profile_seat.c and ps5upload vinput_mbus.c (2026-11-24).
// Version 3 adds read-only enumeration. No bind, input or credential code.
#include "mbus_owner_readonly.h"
#include <errno.h>
#include <inttypes.h>
#include <stddef.h>
#include <string.h>
#include <ps5/kernel.h>
#ifndef PROBE_NATIVE_TEST
#include <ps5/mdbg.h>
#include <unistd.h>
#endif

int sceKernelLoadStartModule(const char *, size_t, const void *, uint32_t, void *, int *);
typedef int (*mbus_init_fn)(uint64_t, uint64_t);
typedef int (*mbus_info_fn)(uint64_t, void *, uint32_t);
static mbus_info_fn device_info;
typedef int (*mbus_enumerate_fn)(const void *, int32_t, void *, int32_t,
                                 int32_t *, int32_t *, uint32_t);
static mbus_enumerate_fn enumerate_devices;
static int layout_reported;

int mbus_discovery_abi_matches(const unsigned char *code)
{
    // Exact 10.20 prologue and record-size check from the existing local module.
    // Relative addresses are deliberately not part of these signatures.
    static const unsigned char prologue[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
        0x41, 0x54, 0x53, 0x48, 0x81, 0xec, 0x18, 0x11, 0x00, 0x00
    };
    static const unsigned char size_check[] = {0x81, 0x7d, 0x10, 0x00, 0x01, 0x00, 0x00};
    return code && !memcmp(code, prologue, sizeof prologue) &&
           !memcmp(code + 0xde, size_check, sizeof size_check);
}

static intptr_t resolve(FILE *report, uint32_t module, const char *nid)
{
    fprintf(report, "stage=before_symbol_resolve module=0x%08" PRIx32 " nid=%s\n", module, nid);
    intptr_t address = kernel_dynlib_resolve(-1, module, nid);
    fprintf(report, "stage=after_symbol_resolve nid=%s address=0x%016" PRIxPTR "\n", nid, (uintptr_t)address);
    return address > 0x10000 && (uint64_t)address < UINT64_C(0x0000800000000000)
        ? address : 0;
}

int mbus_owner_prepare(FILE *report)
{
    device_info = NULL;
    enumerate_devices = NULL;
    layout_reported = 0;
    uint32_t module = 0;
    if (!report) return -EINVAL;
    fprintf(report, "stage=before_mbus_module_lookup\n");
    if (fflush(report)) return -EIO;
    int lookup_rc = kernel_dynlib_handle(-1, "libSceMbus.sprx", &module);
    fprintf(report, "stage=after_mbus_module_lookup rc=%d module=0x%08" PRIx32 "\n", lookup_rc, module);
    if (lookup_rc != 0) {
        fprintf(report, "stage=before_mbus_module_load\n");
        if (fflush(report)) return -EIO;
        int start_result = 0;
        int rc = sceKernelLoadStartModule("/system/common/lib/libSceMbus.sprx",
                                         0, NULL, 0, NULL, &start_result);
        fprintf(report, "stage=after_mbus_module_load rc=0x%08" PRIx32 " start=0x%08" PRIx32 "\n",
                (uint32_t)rc, (uint32_t)start_result);
        if (rc < 0 || start_result < 0) return rc < 0 ? rc : start_result;
        module = (uint32_t)rc;
    }
    mbus_init_fn init = (mbus_init_fn)resolve(report, module, "wRPXMGtkOq0");
    mbus_info_fn info = (mbus_info_fn)resolve(report, module, "RsKVKhSWt28");
    mbus_enumerate_fn enumerate = (mbus_enumerate_fn)resolve(report, module, "KRL-S9qBqXw");
    if (!init || !info || !enumerate) {
        fprintf(report, "stage=symbol_resolve_failed\n");
        return -ENOSYS;
    }
#ifndef PROBE_NATIVE_TEST
    // Read our own mapped code through the SDK's checked copy API. Do not
    // dereference an executable mapping: firmware can make it execute-only.
    unsigned char code[0xe5] = {0};
    fprintf(report, "stage=before_abi_code_copy pid=%ld size=%zu\n", (long)getpid(), sizeof code);
    int copy_rc = mdbg_copyout(getpid(), (intptr_t)enumerate, code, sizeof code);
    fprintf(report, "stage=after_abi_code_copy rc=%d\n", copy_rc);
    if (copy_rc) return -EACCES;
    fprintf(report, "stage=before_abi_compare\n");
    if (!mbus_discovery_abi_matches(code)) {
        fprintf(report, "discovery=unavailable reason=unsupported_enumeration_abi\n");
        return -ENOTSUP;
    }
    fprintf(report, "stage=after_abi_compare match=yes\n");
#endif
    fprintf(report, "stage=before_mbus_init\n");
    if (fflush(report)) return -EIO;
    int rc = init(0, 0);
    fprintf(report, "stage=after_mbus_init rc=0x%08" PRIx32 "\n", (uint32_t)rc);
    if (!rc) { device_info = info; enumerate_devices = enumerate; }
    return rc;
}

int mbus_discover_controllers(FILE *report, controller_snapshot *snapshot)
{
    if (!report || !snapshot || !enumerate_devices) return -EINVAL;
    memset(snapshot, 0, sizeof *snapshot);
    _Alignas(16) unsigned char condition[0x100] = {0};
    _Alignas(16) unsigned char entries[DISCOVERY_CAPACITY][0x100] = {{0}};
    // The module's local condition initializer sets the first 16 bytes and the
    // owner field to all ones. Keep subtype unconstrained and select type at +8.
    memset(condition, 0xff, 16);
    const uint32_t standard_controller = 1, any_owner = UINT32_MAX;
    memcpy(condition + 0xc8, &any_owner, sizeof any_owner);
    int32_t auxiliary_a = -1, auxiliary_b = -1;
    // One unfiltered observation makes the selector layout reviewable from this
    // probe's own data. It never supplies cached IDs or owners to later samples.
    if (!layout_reported) {
        layout_reported = 1;
        fprintf(report, "stage=before_unfiltered_layout_query capacity=%u\n", DISCOVERY_CAPACITY);
        int raw_count = enumerate_devices(condition, 0, entries, DISCOVERY_CAPACITY,
                                          &auxiliary_a, &auxiliary_b, 0x100);
        fprintf(report, "stage=after_unfiltered_layout_query result=%d auxiliary_a=%" PRId32
                " auxiliary_b=%" PRId32 "\n", raw_count, auxiliary_a, auxiliary_b);
        if (raw_count >= 0 && raw_count <= DISCOVERY_CAPACITY) {
            for (int n = 0; n < raw_count; ++n) {
                uint64_t raw_id;
                uint32_t field08, field0c, raw_owner;
                memcpy(&raw_id, entries[n], 8);
                memcpy(&field08, entries[n] + 8, 4);
                memcpy(&field0c, entries[n] + 12, 4);
                memcpy(&raw_owner, entries[n] + 0xc8, 4);
                fprintf(report, "layout_record=%d device=0x%016" PRIx64 " field08=%" PRIu32
                        " field0c=%" PRIu32 " owner_c8=0x%08" PRIx32 "\n",
                        n, raw_id, field08, field0c, raw_owner);
            }
        }
        memset(entries, 0, sizeof entries);
        auxiliary_a = auxiliary_b = -1;
    }
    memcpy(condition + 8, &standard_controller, sizeof standard_controller);
    fprintf(report, "stage=before_controller_discovery filter_offset=8 filter_type=1 subtype=any capacity=%u\n", DISCOVERY_CAPACITY);
    if (fflush(report)) return -EIO;
    int count = enumerate_devices(condition, 0, entries, DISCOVERY_CAPACITY,
                                  &auxiliary_a, &auxiliary_b, 0x100);
    fprintf(report, "stage=after_controller_discovery result=%d auxiliary_a=%" PRId32
            " auxiliary_b=%" PRId32 "\n", count, auxiliary_a, auxiliary_b);
    if (count < 0) return count;
    if (count > DISCOVERY_CAPACITY) return -EOVERFLOW;
    for (int n = 0; n < count; ++n) {
        uint32_t type = 0;
        uint32_t subtype = 0;
        memcpy(&type, entries[n] + 8, sizeof type);
        memcpy(&subtype, entries[n] + 12, sizeof subtype);
        memcpy(&snapshot->records[n].device, entries[n], sizeof(uint64_t));
        memcpy(&snapshot->records[n].owner_at_enumeration, entries[n] + 0xc8, sizeof(uint32_t));
        fprintf(report, "discovery_record=%d type_raw=%" PRIu32 " subtype_raw=%" PRIu32 " device=0x%016" PRIx64
                " owner_raw=0x%08" PRIx32 "\n", n, type, subtype, snapshot->records[n].device,
                snapshot->records[n].owner_at_enumeration);
        if (type != standard_controller) return -EPROTO;
    }
    snapshot->count = (unsigned)count;
    snapshot->auxiliary_a = auxiliary_a;
    snapshot->auxiliary_b = auxiliary_b;
    return 0;
}

int mbus_owner_query(uint64_t device, uint32_t *owner)
{
    if (!owner || !device || device == UINT64_MAX || !device_info) return -EINVAL;
    *owner = UINT32_MAX;
    unsigned char info[0x100] = {0};
    int rc = device_info(device, info, sizeof info);
    if (!rc) memcpy(owner, info + 0xC8, sizeof *owner);
    return rc;
}
