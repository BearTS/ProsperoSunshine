// Test-only declarations. This header must never be used for a PS5 build.
#ifndef PROBE_TEST_KERNEL_H
#define PROBE_TEST_KERNEL_H
#include <stdint.h>
int kernel_dynlib_handle(int pid, const char *name, uint32_t *module);
intptr_t kernel_dynlib_resolve(int pid, uint32_t module, const char *nid);
#endif
