// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <string_view>
#include <vector>

namespace prospero {

// Moonlight app art. An empty or unreadable avatar uses a generic profile silhouette.
std::vector<unsigned char> profile_card(std::string_view profile_name, std::string_view avatar_bytes, bool occupied);

}  // namespace prospero
