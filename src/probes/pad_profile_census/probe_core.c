// SPDX-License-Identifier: GPL-3.0-only
#include "probe_core.h"
#include <inttypes.h>

int controller_report(FILE *output, const ps_console_user *profiles, int nprofiles,
                      enumerate_controllers discover, query_owner lookup)
{
    if (!output || !profiles || nprofiles < 0 || nprofiles > PROBE_MAX_PROFILES ||
        !discover || !lookup) return -1;
    controller_snapshot snapshot = {0};
    unsigned per_profile[PROBE_MAX_PROFILES] = {0};
    int result = discover(output, &snapshot);
    int reliable = !result && snapshot.count < DISCOVERY_CAPACITY;
    if (result || snapshot.count > DISCOVERY_CAPACITY) {
        fprintf(output, "controllers=unknown reason=discovery_failed rc=0x%08" PRIx32 "\n", (uint32_t)result);
        for (int p = 0; p < nprofiles; ++p)
            fprintf(output, "profile=0x%08" PRIx32 " controllers=unknown orphan=unknown\n", profiles[p].id);
        return -1;
    }
    fprintf(output, "discovery=mbus_type1 records=%u capacity=%u auxiliary_a=%" PRId32
            " auxiliary_b=%" PRId32 " coverage=standard_controllers completeness=unverified\n",
            snapshot.count, DISCOVERY_CAPACITY, snapshot.auxiliary_a, snapshot.auxiliary_b);
    for (unsigned index = 0; index < snapshot.count; ++index) {
        const discovered_controller *item = &snapshot.records[index];
        int duplicate = 0;
        for (unsigned prior = 0; prior < index; ++prior)
            if (snapshot.records[prior].device == item->device) duplicate = 1;
        if (!item->device || item->device == UINT64_MAX || duplicate) {
            reliable = 0;
            fprintf(output, "controller_record=%u association=unknown reason=invalid_or_duplicate_id\n", index);
            continue;
        }
        uint32_t owner_now = UINT32_MAX;
        fprintf(output, "controller=0x%016" PRIx64 " stage=before_owner_query\n", item->device);
        if (fflush(output)) return -1;
        int rc = lookup(item->device, &owner_now);
        fprintf(output, "controller=0x%016" PRIx64 " stage=after_owner_query rc=0x%08" PRIx32
                " owner_raw=0x%08" PRIx32 "\n", item->device, (uint32_t)rc, owner_now);
        if (rc) {
            reliable = 0;
            fprintf(output, "controller=0x%016" PRIx64 " association=unknown rc=0x%08" PRIx32 "\n", item->device, (uint32_t)rc);
            continue;
        }
        if (owner_now != item->owner_at_enumeration) {
            reliable = 0;
            fprintf(output, "controller=0x%016" PRIx64 " association=changing owner_at_enumeration=0x%08" PRIx32
                    " owner_now=0x%08" PRIx32 "\n", item->device, item->owner_at_enumeration, owner_now);
            continue;
        }
        if (!owner_now || owner_now == UINT32_MAX) {
            fprintf(output, "controller=0x%016" PRIx64 " association=unassigned source=mbus\n", item->device);
            continue;
        }
        int matched = -1;
        for (int p = 0; p < nprofiles; ++p)
            if (profiles[p].id == owner_now) { matched = p; break; }
        if (matched >= 0) ++per_profile[matched];
        fprintf(output, "controller=0x%016" PRIx64 " reported_owner=0x%08" PRIx32
                " profile_listed=%s state=enumerated source=mbus\n", item->device, owner_now, matched >= 0 ? "yes" : "no");
    }
    for (int p = 0; p < nprofiles; ++p) {
        fprintf(output, "profile=0x%08" PRIx32 " ", profiles[p].id);
        if (reliable) fprintf(output, "controllers=%u ", per_profile[p]);
        else fprintf(output, "controllers=unknown observed_associations=%u ", per_profile[p]);
        fprintf(output, "scope=enumerated_standard_controllers completeness=unverified orphan=unknown\n");
    }
    if (!reliable) fprintf(output, "snapshot=partial reason=query_error_change_or_capacity\n");
    return ferror(output) || fflush(output) ? -1 : 0;
}
