// SPDX-License-Identifier: GPL-3.0-only
#ifndef MBUS_OWNER_READONLY_H
#define MBUS_OWNER_READONLY_H
#include <stdint.h>
#include <stdio.h>
#include "probe_core.h"
int mbus_owner_prepare(FILE *report);
int mbus_owner_query(uint64_t device, uint32_t *owner);
int mbus_discover_controllers(FILE *report, controller_snapshot *snapshot);
int mbus_discovery_abi_matches(const unsigned char *code);
#endif
