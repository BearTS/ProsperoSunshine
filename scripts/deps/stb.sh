#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# shellcheck disable=SC2154  # prefix and src_stb come from scripts/deps.sh
set -euo pipefail

install -m 644 "$src_stb/stb_image.h" "$src_stb/stb_image_write.h" "$src_stb/stb_truetype.h" "$prefix/include/"
install -m 644 "$src_stb/LICENSE" "$prefix/licenses/stb.txt"
