#include "cfrc/services/recommendation_service.hpp"

#include "cfrc/domain/rating.hpp"
#include "cfrc/domain/recommendation.hpp"
#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/database.hpp"
#include "cfrc/services/profile_builder.hpp"
#include "cfrc/services/rating_service.hpp"

#include <spdlog/spdlog.h>

#include <exception>
#include <vector>

namespace cfrc {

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

    result.profile = build_user_profile(
        handle,
        rating_history,
        submissions,
        problems,
        cfg.rating
    );
    result.recommendations = recommend_problems(
        problems,
        result.profile,
        request.filters,
        unix_now()
    );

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
