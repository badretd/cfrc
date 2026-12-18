// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/domain/preferences.hpp"
#include "cfrc/domain/recommendation.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cfrc {

namespace {

constexpr double kMinProbability = 0.01;
constexpr double kMaxProbability = 0.99;
constexpr double kLearningZoneSigma = 0.22;
constexpr double kDifficultyWeight = 0.55;
constexpr double kWeaknessWeight = 0.25;
constexpr double kExplorationWeight = 0.10;
constexpr double kRevisitWeight = 0.12;
constexpr double kQualityWeight = 0.08;
constexpr double kFeedbackBoostWeight = 0.10;
constexpr double kFatigueWeight = 0.08;
constexpr double kDiversityWeight = 0.22;
constexpr double kFatigueWindowDays = 3.0;
// Topic skills are bounded offsets around the global rating. The global rating
// keeps a fixed pseudo-confidence weight so several tags cannot outvote it.
constexpr double kGlobalSkillPriorWeight = 2.0;
constexpr double kMaxTopicSkillDeviation = 250.0;
constexpr double kMaxEffectiveSkillDeviation = 200.0;

std::unordered_set<std::string> normalize_tags(const std::vector<std::string>& tags) {
    std::unordered_set<std::string> result;
    for (const auto& tag : tags) {
        const auto normalized = normalize_tag(tag);
        if (!normalized.empty()) {
            result.insert(normalized);
        }
    }
    return result;
}

std::vector<std::string> normalized_problem_tags(const Problem& problem) {
    std::vector<std::string> result;
    result.reserve(problem.tags.size());
    for (const auto& tag : problem.tags) {
        result.push_back(normalize_tag(tag));
    }
    return result;
}

double similarity(const Problem& lhs, const Problem& rhs) {
    const auto lhs_tags = normalize_tags(lhs.tags);
    const auto rhs_tags = normalize_tags(rhs.tags);

    double tag_similarity = 0.0;
    if (lhs_tags.empty() && rhs_tags.empty()) {
        // Two untagged problems are in the same undifferentiated bucket rather
        // than being maximally diverse; otherwise untagged problems monopolize
        // the top of the list.
        tag_similarity = 1.0;
    } else if (!lhs_tags.empty() || !rhs_tags.empty()) {
        std::size_t intersection = 0;
        for (const auto& tag : lhs_tags) {
            if (rhs_tags.contains(tag)) {
                ++intersection;
            }
        }
        const std::size_t union_size = lhs_tags.size() + rhs_tags.size() - intersection;
        if (union_size > 0) {
            tag_similarity = static_cast<double>(intersection) / static_cast<double>(union_size);
        }
    }

    double rating_similarity = 0.0;
    if (lhs.rating && rhs.rating) {
        const double diff = std::abs(*lhs.rating - *rhs.rating);
        rating_similarity = std::max(0.0, 1.0 - diff / 400.0);
    }

    const double contest_similarity = lhs.contest_id == rhs.contest_id ? 1.0 : 0.0;
    return std::clamp(
        0.65 * tag_similarity + 0.25 * rating_similarity + 0.10 * contest_similarity,
        0.0,
        1.0
    );
}

void add_reasons(
    Recommendation& recommendation,
    const UserProfile& profile,
    const std::vector<std::string>& tags,
    double effective_skill,
    double weakness,
    double exploration,
    double revisit,
    double predicted_probability,
    double target_offset,
    double feedback_boost,
    const std::unordered_map<std::string, double>& tag_boost
) {
    const int percent = static_cast<int>(std::lround(predicted_probability * 100.0));
    if (predicted_probability >= 0.25 && predicted_probability <= 0.65) {
        recommendation.reasons.push_back(
            "difficulty fits learning zone (predicted solve probability ~" +
            std::to_string(percent) + "%)"
        );
    } else if (predicted_probability > 0.65) {
        recommendation.reasons.push_back(
            "confidence builder (predicted solve probability ~" +
            std::to_string(percent) + "%)"
        );
    } else {
        recommendation.reasons.push_back(
            "stretch problem (predicted solve probability ~" +
            std::to_string(percent) + "%)"
        );
    }

    std::string weakest_tag;
    double weakest_score = 0.0;
    std::string explored_tag;
    double lowest_attempts = std::numeric_limits<double>::infinity();

    for (const auto& tag : tags) {
        const auto it = profile.tags.find(tag);
        if (it == profile.tags.end()) {
            if (0.0 < lowest_attempts) {
                lowest_attempts = 0.0;
                explored_tag = tag;
            }
            continue;
        }
        const auto& skill = it->second;
        const double gap = std::clamp(
            (profile.rating - skill.skill) / kSkillRatingScale,
            0.0,
            1.0
        );
        const double candidate = gap * skill.confidence;
        if (candidate > weakest_score) {
            weakest_score = candidate;
            weakest_tag = tag;
        }
        if (static_cast<double>(skill.attempts) < lowest_attempts) {
            lowest_attempts = static_cast<double>(skill.attempts);
            explored_tag = tag;
        }
    }

    if (weakness >= 0.15 && !weakest_tag.empty()) {
        const auto& skill = profile.tags.at(weakest_tag);
        recommendation.reasons.push_back(
            "targets weak topic: " + weakest_tag +
            " (estimated skill " + std::to_string(static_cast<int>(std::lround(skill.skill))) + ")"
        );
    }

    if (exploration >= 0.5 && !explored_tag.empty()) {
        if (lowest_attempts <= 0.0) {
            recommendation.reasons.push_back("unexplored topic: " + explored_tag);
        } else {
            recommendation.reasons.push_back(
                "adds variety in: " + explored_tag + " (" +
                std::to_string(static_cast<int>(lowest_attempts)) + " attempts)"
            );
        }
    }

    if (revisit > 0.0) {
        recommendation.reasons.push_back("revisit: previously attempted, not solved");
    }

    if (std::abs(target_offset) >= 0.01) {
        recommendation.reasons.push_back(
            target_offset > 0.0
                ? "difficulty eased based on your feedback"
                : "difficulty raised based on your feedback"
        );
    }

    if (feedback_boost >= 0.15) {
        std::string best_tag;
        double best_boost = 0.0;
        for (const auto& tag : tags) {
            const auto it = tag_boost.find(tag);
            if (it != tag_boost.end() && it->second > best_boost) {
                best_boost = it->second;
                best_tag = tag;
            }
        }
        if (!best_tag.empty()) {
            recommendation.reasons.push_back("matches your interest: " + best_tag);
        }
    }

    (void)effective_skill;
}

} // namespace

double solve_probability(double skill_rating, int problem_rating) {
    const double z = (skill_rating - static_cast<double>(problem_rating)) / kSkillRatingScale;
    const double probability = 1.0 / (1.0 + std::exp(-z));
    return std::clamp(probability, kMinProbability, kMaxProbability);
}

std::vector<Recommendation> recommend_problems(
    const std::vector<Problem>& problems,
    const UserProfile& profile,
    const RecommendationFilters& filters,
    std::int64_t now_seconds
) {
    if (filters.limit == 0) {
        return {};
    }

    const auto include_tags = normalize_tags(filters.include_tags);
    const auto exclude_tags = normalize_tags(filters.exclude_tags);
    const double base_target_probability = std::clamp(filters.target_solve_probability, 0.1, 0.9);

    struct Candidate {
        Recommendation recommendation;
        std::size_t original_index = 0;
    };

    std::vector<Candidate> pool;

    for (std::size_t problem_index = 0; problem_index < problems.size(); ++problem_index) {
        const auto& problem = problems[problem_index];
        if (!problem.rating) {
            continue;
        }
        if (filters.min_rating && *problem.rating < *filters.min_rating) {
            continue;
        }
        if (filters.max_rating && *problem.rating > *filters.max_rating) {
            continue;
        }

        const auto tags = normalized_problem_tags(problem);
        const std::unordered_set<std::string> tag_set(tags.begin(), tags.end());

        if (!include_tags.empty()) {
            bool matches = false;
            for (const auto& tag : include_tags) {
                if (tag_set.contains(tag)) {
                    matches = true;
                    break;
                }
            }
            if (!matches) {
                continue;
            }
        }
        if (!exclude_tags.empty()) {
            bool excluded = false;
            for (const auto& tag : exclude_tags) {
                if (tag_set.contains(tag)) {
                    excluded = true;
                    break;
                }
            }
            if (excluded) {
                continue;
            }
        }

        const std::string key = problem.key();
        if (profile.solved_keys.contains(key) || filters.excluded_keys.contains(key)) {
            continue;
        }

        const auto last_attempt_it = profile.last_attempt_time.find(key);
        const auto attempt_it = profile.attempt_counts.find(key);
        const bool was_attempted = attempt_it != profile.attempt_counts.end() && attempt_it->second > 0;

        if (was_attempted && !filters.allow_recently_attempted && last_attempt_it != profile.last_attempt_time.end()) {
            const auto age = now_seconds - last_attempt_it->second;
            if (age >= 0 && age < filters.revisit_cooldown_seconds) {
                continue;
            }
        }

        double weighted_offset_sum = 0.0;
        double skill_weight = 0.0;
        double weakness = 0.0;
        double exploration = 0.0;
        double fatigue = 0.0;
        double target_offset_sum = 0.0;
        int target_offset_count = 0;
        double feedback_boost = 0.0;

        for (const auto& tag : tags) {
            const auto offset_it = filters.tag_target_offsets.find(tag);
            if (offset_it != filters.tag_target_offsets.end()) {
                target_offset_sum += offset_it->second;
                ++target_offset_count;
            }
            const auto boost_it = filters.tag_boost.find(tag);
            if (boost_it != filters.tag_boost.end()) {
                feedback_boost = std::max(feedback_boost, boost_it->second);
            }

            const auto skill_it = profile.tags.find(tag);
            if (skill_it == profile.tags.end()) {
                exploration = std::max(exploration, 1.0);
                continue;
            }
            const auto& skill = skill_it->second;
            const double confidence = std::clamp(skill.confidence, 0.0, 1.0);
            const double bounded_skill = std::clamp(
                skill.skill,
                static_cast<double>(profile.rating) - kMaxTopicSkillDeviation,
                static_cast<double>(profile.rating) + kMaxTopicSkillDeviation
            );
            weighted_offset_sum += (bounded_skill - static_cast<double>(profile.rating)) * confidence;
            skill_weight += confidence;

            const double gap = std::clamp(
                (profile.rating - skill.skill) / kSkillRatingScale,
                0.0,
                1.0
            );
            weakness = std::max(weakness, gap * confidence);
            exploration = std::max(exploration, 1.0 / (1.0 + static_cast<double>(skill.attempts)));

            if (skill.last_attempt_time > 0 && now_seconds > skill.last_attempt_time) {
                const double age_days =
                    static_cast<double>(now_seconds - skill.last_attempt_time) / 86400.0;
                if (age_days < kFatigueWindowDays) {
                    fatigue = std::max(fatigue, (kFatigueWindowDays - age_days) / kFatigueWindowDays);
                }
            }
        }

        double effective_skill = static_cast<double>(profile.rating);
        if (skill_weight > 0.0) {
            const double topic_offset = weighted_offset_sum /
                (kGlobalSkillPriorWeight + skill_weight);
            effective_skill += std::clamp(
                topic_offset,
                -kMaxEffectiveSkillDeviation,
                kMaxEffectiveSkillDeviation
            );
        }
        const double predicted_probability = solve_probability(effective_skill, *problem.rating);
        const double target_offset = target_offset_count > 0
            ? target_offset_sum / static_cast<double>(target_offset_count)
            : 0.0;
        const double target_probability = std::clamp(
            base_target_probability + target_offset,
            0.1,
            0.9
        );
        const double probability_error =
            (predicted_probability - target_probability) / kLearningZoneSigma;
        const double difficulty_fit = std::exp(-(probability_error * probability_error));

        double revisit = 0.0;
        if (was_attempted) {
            revisit = std::min(1.0, 0.6 + 0.1 * static_cast<double>(attempt_it->second - 1));
        }

        const double quality = std::clamp(
            std::log1p(static_cast<double>(std::max(0, problem.solved_count))) /
                std::log1p(200000.0),
            0.0,
            1.0
        );

        ScoreBreakdown breakdown;
        breakdown.difficulty_fit = difficulty_fit;
        breakdown.weakness = weakness;
        breakdown.exploration = exploration;
        breakdown.revisit = revisit;
        breakdown.quality = quality;
        breakdown.feedback_boost = feedback_boost;
        breakdown.fatigue_penalty = fatigue;

        const double base_score =
            kDifficultyWeight * difficulty_fit +
            kWeaknessWeight * weakness +
            kExplorationWeight * exploration +
            kRevisitWeight * revisit +
            kQualityWeight * quality +
            kFeedbackBoostWeight * feedback_boost -
            kFatigueWeight * fatigue;

        Recommendation recommendation;
        recommendation.problem = problem;
        recommendation.score = base_score;
        recommendation.predicted_solve_probability = predicted_probability;
        recommendation.breakdown = breakdown;
        add_reasons(
            recommendation,
            profile,
            tags,
            effective_skill,
            weakness,
            exploration,
            revisit,
            predicted_probability,
            target_offset,
            feedback_boost,
            filters.tag_boost
        );
        pool.push_back(Candidate{std::move(recommendation), problem_index});
    }

    std::sort(pool.begin(), pool.end(), [](const Candidate& lhs, const Candidate& rhs) {
        if (std::abs(lhs.recommendation.score - rhs.recommendation.score) > 1e-12) {
            return lhs.recommendation.score > rhs.recommendation.score;
        }
        if (lhs.recommendation.problem.contest_id != rhs.recommendation.problem.contest_id) {
            return lhs.recommendation.problem.contest_id < rhs.recommendation.problem.contest_id;
        }
        if (lhs.recommendation.problem.index != rhs.recommendation.problem.index) {
            return lhs.recommendation.problem.index < rhs.recommendation.problem.index;
        }
        return lhs.original_index < rhs.original_index;
    });

    std::vector<Recommendation> selected;
    selected.reserve(std::min(filters.limit, pool.size()));

    while (!pool.empty() && selected.size() < filters.limit) {
        std::size_t best_index = 0;
        double best_adjusted_score = -std::numeric_limits<double>::infinity();
        double best_diversity_penalty = 0.0;

        for (std::size_t i = 0; i < pool.size(); ++i) {
            double max_similarity = 0.0;
            for (const auto& chosen : selected) {
                max_similarity = std::max(
                    max_similarity,
                    similarity(pool[i].recommendation.problem, chosen.problem)
                );
            }
            const double diversity_penalty = kDiversityWeight * max_similarity;
            const double adjusted_score = pool[i].recommendation.score - diversity_penalty;

            if (adjusted_score > best_adjusted_score + 1e-12) {
                best_adjusted_score = adjusted_score;
                best_index = i;
                best_diversity_penalty = diversity_penalty;
            }
        }

        auto chosen = std::move(pool[best_index]);
        pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(best_index));
        chosen.recommendation.breakdown.diversity_penalty = best_diversity_penalty;
        chosen.recommendation.score = best_adjusted_score;
        selected.push_back(std::move(chosen.recommendation));
    }

    return selected;
}

} // namespace cfrc
