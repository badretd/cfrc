// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/infra/config.hpp"
#include "cfrc/domain/rating.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace cfrc {

struct RatingHistoryResult {
    std::vector<RatingChange> contests;
    bool from_cache = false;
    bool stale = false;
    std::int64_t fetched_at = 0;
};

/// Loads rating history using a local cache with configurable freshness.
/// Falls back to stale cache data if refreshing fails.
RatingHistoryResult load_rating_history(
    const Config& cfg,
    const std::string& handle,
    bool force_refresh = false,
    std::int64_t max_age_seconds = 30 * 60
);

} // namespace cfrc
