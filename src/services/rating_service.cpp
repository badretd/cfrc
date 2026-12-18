// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/services/rating_service.hpp"

#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/codeforces.hpp"

#include <spdlog/spdlog.h>

namespace cfrc {

RatingHistoryResult load_rating_history(
    const Config& cfg,
    const std::string& handle,
    bool force_refresh,
    std::int64_t max_age_seconds
) {
    auto cached = load_rating_cache(handle);
    if (cached && cached->api_url != cfg.api_url) {
        spdlog::debug(
            "Ignoring rating cache for '{}' because it belongs to a different API URL",
            handle
        );
        cached.reset();
    }
    const auto now = unix_now();

    if (!force_refresh && cached && cached->fetched_at <= now &&
        now - cached->fetched_at <= max_age_seconds) {
        spdlog::debug("Using fresh rating cache for '{}'", handle);
        return RatingHistoryResult{cached->contests, true, false, cached->fetched_at};
    }

    try {
        auto history = fetch_rating_history(
            cfg.api_url,
            handle,
            cfg.api_timeout_seconds,
            cfg.api_retries
        );

        try {
            save_rating_cache(RatingCacheEntry{handle, cfg.api_url, now, history});
        } catch (const std::exception& err) {
            spdlog::warn("Could not write rating cache for '{}': {}", handle, err.what());
        }

        return RatingHistoryResult{std::move(history), false, false, now};
    } catch (const std::exception& err) {
        if (cached) {
            spdlog::warn(
                "Failed to refresh rating history for '{}': {}; using stale cached data",
                handle,
                err.what()
            );
            return RatingHistoryResult{cached->contests, true, true, cached->fetched_at};
        }
        throw;
    }
}

} // namespace cfrc
