// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/data.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cfrc {

inline constexpr double kSkillRatingScale = 300.0;

struct TopicSkill {
    std::string tag;
    double skill = 1200.0;
    double confidence = 0.0;
    int attempts = 0;
    int solved = 0;
    std::int64_t last_attempt_time = 0;

    bool operator==(const TopicSkill&) const = default;
};

struct UserProfile {
    std::string handle;
    int rating = 1200;
    std::size_t rated_contests = 0;
    std::int64_t last_contest_time = 0;
    std::size_t submission_count = 0;
    std::size_t solved_count = 0;
    std::unordered_set<std::string> solved_keys;
    std::unordered_map<std::string, int> attempt_counts;
    std::unordered_map<std::string, std::int64_t> last_attempt_time;
    std::unordered_map<std::string, TopicSkill> tags;
};

struct RecommendationFilters {
    std::size_t limit = 10;
    std::optional<int> min_rating;
    std::optional<int> max_rating;
    std::vector<std::string> include_tags;
    std::vector<std::string> exclude_tags;
    std::unordered_set<std::string> excluded_keys;
    std::unordered_map<std::string, double> tag_target_offsets;
    std::unordered_map<std::string, double> tag_boost;
    bool explain = false;
    bool allow_recently_attempted = false;
    std::int64_t revisit_cooldown_seconds = 7 * 24 * 60 * 60;
    double target_solve_probability = 0.42;
};

struct ScoreBreakdown {
    double difficulty_fit = 0.0;
    double weakness = 0.0;
    double exploration = 0.0;
    double revisit = 0.0;
    double quality = 0.0;
    double feedback_boost = 0.0;
    double fatigue_penalty = 0.0;
    double diversity_penalty = 0.0;
};

struct Recommendation {
    Problem problem;
    double score = 0.0;
    double predicted_solve_probability = 0.0;
    ScoreBreakdown breakdown;
    std::vector<std::string> reasons;

    bool operator==(const Recommendation&) const = default;
};

/// Logistic estimate of solve probability for a problem rating.
double solve_probability(double skill_rating, int problem_rating);

/// Pure recommendation engine over a problem catalog and a built user profile.
/// Results are deterministic for the same inputs.
std::vector<Recommendation> recommend_problems(
    const std::vector<Problem>& problems,
    const UserProfile& profile,
    const RecommendationFilters& filters,
    std::int64_t now_seconds
);

} // namespace cfrc
