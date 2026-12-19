// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace cfrc {

/// Normalizes a tag name: trims edges, lowercases, preserves internal spaces.
std::string normalize_tag(std::string value);

struct UserPreferences {
    int default_limit = 10;
    double target_solve_probability = 0.42;
    int revisit_cooldown_days = 7;
    bool allow_recently_attempted = false;
    bool hide_tags = false;
    std::optional<int> min_rating;
    std::optional<int> max_rating;
    std::vector<std::string> include_tags;
    std::vector<std::string> exclude_tags;

    bool operator==(const UserPreferences&) const = default;
};

} // namespace cfrc
