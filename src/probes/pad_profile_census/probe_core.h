// SPDX-License-Identifier: GPL-3.0-only
#ifndef PAD_PROFILE_DISCOVERY_CORE_H
#define PAD_PROFILE_DISCOVERY_CORE_H
#include <stdint.h>
#include <stdio.h>
#include "console_users.h"
#define PROBE_MAX_PROFILES 16
#define DISCOVERY_CAPACITY 16
typedef struct {
    uint64_t device;
    uint32_t owner_at_enumeration;
} discovered_controller;
typedef struct {
    unsigned count;
    int32_t auxiliary_a, auxiliary_b; /* Uninterpreted native outputs. */
    discovered_controller records[DISCOVERY_CAPACITY];
} controller_snapshot;
typedef int (*enumerate_controllers)(FILE *, controller_snapshot *);
typedef int (*query_owner)(uint64_t, uint32_t *);
int controller_report(FILE *, const ps_console_user *, int,
                      enumerate_controllers, query_owner);
#endif
