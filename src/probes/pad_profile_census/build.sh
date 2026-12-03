#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail
: "${TMPDIR:?Set TMPDIR to an existing task scratch directory}"
sdk=$(realpath -- "${1:?Pass the existing PS5 payload SDK directory}")
output=$(realpath -m -- "${2:?Pass an output ELF path}")
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
cd -- "$root"
"$sdk/bin/prospero-clang" -std=c11 -Wall -Wextra -Werror -O2 -I. \
  pad_profile_direct.c probe_core.c mbus_owner_readonly.c console_users.c user_service.c \
  -lSceUserService -lpthread -o "$output"
