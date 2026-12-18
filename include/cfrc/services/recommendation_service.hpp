// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/recommendation.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/services/sync_service.hpp"

#include <optional>
#include <string>
#include <vector>

namespace cfrc {

struct RecommendationRequest {
    std::optional<std::size_t> limit;
    std::optional<int> min_rating;
    std::optional<int> max_rating;
    std::optional<std::vector<std::string>> include_tags;
    std::optional<std::vector<std::string>> exclude_tags;
    std::optional<double> target_solve_probability;
    std::optional<int> revisit_cooldown_days;
    std::optional<bool> allow_recently_attempted;
    bool explain = false;
    bool refresh = false;
    bool record_history = true;
};

struct RecommendationResult {
    UserProfile profile;
    std::vector<Recommendation> recommendations;
    DataSyncResult sync;
};

/// Syncs cached data as needed, applies preferences and feedback, builds the
/// user profile and returns recommendations.
RecommendationResult generate_recommendations(
    const Config& cfg,
    const std::string& handle,
    const RecommendationRequest& request = {}
);

} // namespace cfrc
