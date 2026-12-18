// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/services/recommendation_service.hpp"

#include "cfrc/domain/feedback.hpp"
#include "cfrc/domain/preferences.hpp"
#include "cfrc/domain/rating.hpp"
#include "cfrc/domain/recommendation.hpp"
#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/database.hpp"
#include "cfrc/services/profile_builder.hpp"
#include "cfrc/services/rating_service.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <exception>
#include <string>
#include <unordered_map>
#include <vector>

namespace cfrc {

namespace {

RecommendationFilters build_filters(
    const Config& cfg,
    const RecommendationRequest& request
) {
    RecommendationFilters filters;
    filters.limit = static_cast<std::size_t>(cfg.preferences.default_limit);
    filters.target_solve_probability = cfg.preferences.target_solve_probability;
    filters.revisit_cooldown_seconds =
        static_cast<std::int64_t>(cfg.preferences.revisit_cooldown_days) * 86400;
    filters.allow_recently_attempted = cfg.preferences.allow_recently_attempted;
    filters.min_rating = cfg.preferences.min_rating;
    filters.max_rating = cfg.preferences.max_rating;
    filters.include_tags = cfg.preferences.include_tags;
    filters.exclude_tags = cfg.preferences.exclude_tags;

    if (request.limit) {
        if (*request.limit == 0) {
            throw ConfigError("Recommendation limit must be greater than zero");
        }
        filters.limit = *request.limit;
    }
    if (request.min_rating) {
        filters.min_rating = *request.min_rating;
    }
    if (request.max_rating) {
        filters.max_rating = *request.max_rating;
    }
    if (request.include_tags) {
        filters.include_tags = *request.include_tags;
    }
    if (request.exclude_tags) {
        filters.exclude_tags = *request.exclude_tags;
    }
    if (request.target_solve_probability) {
        if (*request.target_solve_probability < 0.10 ||
            *request.target_solve_probability > 0.90) {
            throw ConfigError("Target solve probability must be between 0.10 and 0.90");
        }
        filters.target_solve_probability = *request.target_solve_probability;
    }
    if (request.revisit_cooldown_days) {
        if (*request.revisit_cooldown_days < 0) {
            throw ConfigError("Revisit cooldown days must be non-negative");
        }
        filters.revisit_cooldown_seconds =
            static_cast<std::int64_t>(*request.revisit_cooldown_days) * 86400;
    }
    if (request.allow_recently_attempted) {
        filters.allow_recently_attempted = *request.allow_recently_attempted;
    }
    if (filters.min_rating && filters.max_rating &&
        *filters.min_rating > *filters.max_rating) {
        throw ConfigError("min rating must be <= max rating");
    }
    filters.explain = request.explain;
    return filters;
}

void apply_feedback(
    const CacheDatabase& database,
    const std::string& handle,
    const std::vector<Problem>& problems,
    RecommendationFilters& filters
) {
    std::unordered_map<std::string, const Problem*> problem_by_key;
    problem_by_key.reserve(problems.size());
    for (const auto& problem : problems) {
        problem_by_key.emplace(problem.key(), &problem);
    }

    const auto feedback = database.load_feedback(handle);
    for (const auto& entry : feedback) {
        filters.excluded_keys.insert(entry.problem_key());

        const auto problem_it = problem_by_key.find(entry.problem_key());
        if (problem_it == problem_by_key.end()) {
            continue;
        }
        for (const auto& raw_tag : problem_it->second->tags) {
            const auto tag = normalize_tag(raw_tag);
            if (tag.empty()) {
                continue;
            }
            switch (entry.kind) {
                case FeedbackKind::Skip:
                    break;
                case FeedbackKind::TooEasy:
                    filters.tag_target_offsets[tag] -= 0.05;
                    break;
                case FeedbackKind::TooHard:
                    filters.tag_target_offsets[tag] += 0.05;
                    break;
                case FeedbackKind::Interested:
                    filters.tag_boost[tag] = std::min(1.0, filters.tag_boost[tag] + 0.25);
                    break;
            }
        }
    }

    for (auto& [tag, offset] : filters.tag_target_offsets) {
        (void)tag;
        offset = std::clamp(offset, -0.30, 0.30);
    }
}

} // namespace

RecommendationResult generate_recommendations(
    const Config& cfg,
    const std::string& handle,
    const RecommendationRequest& request
) {
    if (handle.empty()) {
        throw ConfigError("Cannot generate recommendations: handle is empty");
    }

    RecommendationResult result;
    result.sync = sync_codeforces_data(
        cfg,
        handle,
        SyncOptions{request.refresh}
    );

    CacheDatabase database;
    const auto problems = database.load_problems();
    const auto submissions = database.load_submissions(handle);

    std::vector<RatingChange> rating_history;
    try {
        rating_history = load_rating_history(cfg, handle, request.refresh).contests;
    } catch (const std::exception& err) {
        spdlog::warn(
            "Could not load rating history for '{}': {}; continuing with config rating",
            handle,
            err.what()
        );
    }

    auto filters = build_filters(cfg, request);
    apply_feedback(database, handle, problems, filters);

    result.profile = build_user_profile(
        handle,
        rating_history,
        submissions,
        problems,
        cfg.rating
    );
    const auto now = unix_now();
    result.recommendations = recommend_problems(
        problems,
        result.profile,
        filters,
        now
    );

    if (request.record_history && !result.recommendations.empty()) {
        try {
            database.record_recommendations(handle, result.recommendations, now);
        } catch (const std::exception& err) {
            spdlog::warn("Could not record recommendation history: {}", err.what());
        }
    }

    spdlog::debug(
        "Generated {} recommendations for '{}' (rating {}, {} solved, {} submissions)",
        result.recommendations.size(),
        handle,
        result.profile.rating,
        result.profile.solved_count,
        result.profile.submission_count
    );

    return result;
}

} // namespace cfrc
