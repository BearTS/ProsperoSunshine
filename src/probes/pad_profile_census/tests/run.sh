#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail
scratch=$(realpath -m -- "${1:?Pass a new test scratch directory}")
mkdir -- "$scratch"
export TMPDIR="$scratch"
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd -- "$root"
cc=${CC:-cc}
"$cc" -std=c11 -D_POSIX_C_SOURCE=200809L -DPROBE_NATIVE_TEST -Wall -Wextra -Werror \
  -fsanitize=address,undefined -I. -Itests \
  probe_core.c mbus_owner_readonly.c tests/test_discovery.c -o "$scratch/test_discovery"
"$scratch/test_discovery"
"$cc" -std=c11 -D_POSIX_C_SOURCE=200809L -DPROBE_NATIVE_TEST -Wall -Wextra -Werror \
  -pthread -I. pad_profile_direct.c probe_core.c tests/periodic_mocks.c -o "$scratch/test_periodic"
python3 -B tests/test_periodic.py "$scratch/test_periodic" "$scratch"
