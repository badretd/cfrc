// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/services/profile_builder.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cfrc {

namespace {

// Topic skill is anchored to the user's current Codeforces rating. The online
// update is intentionally conservative: it is damped by logistic informativeness
// (so grinding easy solved problems is nearly uninformative), shrunk back toward
// the global rating, and clamped to a bounded deviation from that rating.
constexpr double kSkillUpdateRate = 0.10;
constexpr double kAnchorShrinkRate = 0.08;
constexpr double kMaxTopicSkillOffset = 250.0;
constexpr double kSkillRecencyHalfLifeSeconds = 180.0 * 86400.0;
constexpr double kConfidencePrior = 5.0;

double recency_weight(std::int64_t timestamp, std::int64_t latest_timestamp) {
    if (latest_timestamp <= timestamp) {
        return 1.0;
    }
    const double age_seconds = static_cast<double>(latest_timestamp - timestamp);
    return std::pow(0.5, age_seconds / kSkillRecencyHalfLifeSeconds);
}

std::string submission_problem_key(const Submission& submission) {
    return std::to_string(submission.contest_id) + "/" + submission.problem_index;
}

} // namespace

UserProfile build_user_profile(
    const std::string& handle,
    const std::vector<RatingChange>& rating_history,
    const std::vector<Submission>& submissions,
    const std::vector<Problem>& problems,
    const std::optional<int>& fallback_rating
) {
    UserProfile profile;
    profile.handle = handle;
    profile.submission_count = submissions.size();
    profile.rated_contests = rating_history.size();

    if (!rating_history.empty()) {
        profile.rating = rating_history.back().new_rating;
        profile.last_contest_time = rating_history.back().update_time_seconds;
    } else if (fallback_rating) {
        profile.rating = *fallback_rating;
    } else {
        profile.rating = 1200;
    }

    std::unordered_map<std::string, const Problem*> problem_by_key;
    problem_by_key.reserve(problems.size());
    for (const auto& problem : problems) {
        problem_by_key.emplace(problem.key(), &problem);
    }

    for (const auto& submission : submissions) {
        const std::string key = submission_problem_key(submission);
        profile.attempt_counts[key] += 1;
        const auto it = profile.last_attempt_time.find(key);
        if (it == profile.last_attempt_time.end() ||
            submission.creation_time_seconds > it->second) {
            profile.last_attempt_time[key] = submission.creation_time_seconds;
        }
        if (submission.solved()) {
            profile.solved_keys.insert(key);
        }
    }
    profile.solved_count = profile.solved_keys.size();

    struct AttemptedProblem {
        std::int64_t last_time = 0;
        const Problem* problem = nullptr;
        bool solved = false;
    };
    std::vector<AttemptedProblem> attempted;
    attempted.reserve(profile.attempt_counts.size());

    for (const auto& [key, attempts] : profile.attempt_counts) {
        (void)attempts;
        const auto problem_it = problem_by_key.find(key);
        if (problem_it == problem_by_key.end()) {
            continue;
        }
        const Problem* problem = problem_it->second;
        if (!problem->rating.has_value()) {
            continue;
        }
        AttemptedProblem item;
        item.last_time = profile.last_attempt_time[key];
        item.problem = problem;
        item.solved = profile.solved_keys.contains(key);
        attempted.push_back(item);
    }

    std::sort(attempted.begin(), attempted.end(), [](const AttemptedProblem& lhs, const AttemptedProblem& rhs) {
        if (lhs.last_time != rhs.last_time) {
            return lhs.last_time < rhs.last_time;
        }
        return lhs.problem->key() < rhs.problem->key();
    });

    const std::int64_t latest_attempt_time = attempted.empty()
        ? 0
        : attempted.back().last_time;
    const double anchor = static_cast<double>(profile.rating);

    for (const auto& item : attempted) {
        const Problem& problem = *item.problem;
        const double weight = recency_weight(item.last_time, latest_attempt_time);
        for (const auto& tag : problem.tags) {
            auto& skill = profile.tags[tag];
            if (skill.tag.empty()) {
                skill.tag = tag;
                skill.skill = anchor;
            }

            const double predicted = solve_probability(skill.skill, *problem.rating);
            const double outcome = item.solved ? 1.0 : 0.0;
            // Fisher-information-style damping: outcomes near p=0/1 carry little
            // signal about level, which suppresses selection bias from easy solves.
            const double informativeness = 4.0 * predicted * (1.0 - predicted);
            double offset = skill.skill - anchor;
            offset += kSkillUpdateRate * weight * informativeness *
                (outcome - predicted) * kSkillRatingScale;
            offset *= (1.0 - kAnchorShrinkRate * weight);
            offset = std::clamp(
                offset,
                -kMaxTopicSkillOffset,
                kMaxTopicSkillOffset
            );
            skill.skill = std::clamp(anchor + offset, 0.0, 4500.0);

            skill.attempts += 1;
            if (item.solved) {
                skill.solved += 1;
            }
            skill.last_attempt_time = std::max(skill.last_attempt_time, item.last_time);
            skill.confidence = static_cast<double>(skill.attempts) /
                (static_cast<double>(skill.attempts) + kConfidencePrior);
        }
    }

    return profile;
}

} // namespace cfrc
