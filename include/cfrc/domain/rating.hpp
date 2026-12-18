// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace cfrc {

struct RatingChange {
    int contest_id = 0;
    std::string contest_name;
    int rank = 0;
    std::int64_t update_time_seconds = 0;
    int old_rating = 0;
    int new_rating = 0;

    int delta() const noexcept { return new_rating - old_rating; }
    bool operator==(const RatingChange&) const = default;
};

struct RatingStats {
    int current_rating = 0;
    int max_rating = 0;
    int min_rating = 0;
    int best_delta = 0;
    int worst_delta = 0;
    std::size_t contest_count = 0;

    bool operator==(const RatingStats&) const = default;
};

/// Computes summary stats from chronological rating history.
RatingStats compute_rating_stats(const std::vector<RatingChange>& history);

/// Returns the last `count` contests, or all if count == 0 or >= history.size().
std::vector<RatingChange> tail_history(const std::vector<RatingChange>& history, std::size_t count);

/// Formats a Unix timestamp as YYYY-MM-DD (UTC).
std::string format_contest_date(std::int64_t update_time_seconds);

} // namespace cfrc
