// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/domain/rating.hpp"

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <limits>
#include <sstream>

namespace cfrc {

RatingStats compute_rating_stats(const std::vector<RatingChange>& history) {
    RatingStats stats;
    if (history.empty()) {
        return stats;
    }

    stats.contest_count = history.size();
    stats.current_rating = history.back().new_rating;
    stats.max_rating = std::numeric_limits<int>::min();
    stats.min_rating = std::numeric_limits<int>::max();
    stats.best_delta = std::numeric_limits<int>::min();
    stats.worst_delta = std::numeric_limits<int>::max();

    for (const auto& change : history) {
        stats.max_rating = std::max(stats.max_rating, change.new_rating);
        stats.min_rating = std::min(stats.min_rating, change.new_rating);
        const int delta = change.delta();
        stats.best_delta = std::max(stats.best_delta, delta);
        stats.worst_delta = std::min(stats.worst_delta, delta);
    }

    return stats;
}

std::vector<RatingChange> tail_history(const std::vector<RatingChange>& history, std::size_t count) {
    if (count == 0 || count >= history.size()) {
        return history;
    }
    return {history.end() - static_cast<std::ptrdiff_t>(count), history.end()};
}

std::string format_contest_date(std::int64_t update_time_seconds) {
    if (update_time_seconds <= 0) {
        return "-";
    }

    const auto sys_time = std::chrono::system_clock::time_point{
        std::chrono::seconds{update_time_seconds}
    };
    const auto day_point = std::chrono::floor<std::chrono::days>(sys_time);
    const std::chrono::year_month_day date{day_point};

    std::ostringstream out;
    out << std::setfill('0') << std::setw(4) << static_cast<int>(date.year()) << '-'
        << std::setw(2) << static_cast<unsigned>(date.month()) << '-'
        << std::setw(2) << static_cast<unsigned>(date.day());
    return out.str();
}

} // namespace cfrc
