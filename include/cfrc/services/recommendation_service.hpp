#pragma once

#include "cfrc/domain/recommendation.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/services/sync_service.hpp"

#include <string>
#include <vector>

namespace cfrc {

struct RecommendationRequest {
    RecommendationFilters filters;
    bool refresh = false;
};

struct RecommendationResult {
    UserProfile profile;
    std::vector<Recommendation> recommendations;
    DataSyncResult sync;
};

/// Syncs cached data as needed, builds the user profile and returns recommendations.
RecommendationResult generate_recommendations(
    const Config& cfg,
    const std::string& handle,
    const RecommendationRequest& request = {}
);

} // namespace cfrc
