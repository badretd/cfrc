// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/services/sync_service.hpp"

#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/codeforces.hpp"
#include "cfrc/infra/database.hpp"

#include <spdlog/spdlog.h>

#include <exception>
#include <optional>
#include <string>

namespace cfrc {

namespace {

bool is_fresh(const SyncState& state, std::int64_t now, std::int64_t max_age_seconds) {
    return state.fetched_at <= now && now - state.fetched_at <= max_age_seconds;
}

} // namespace

DataSyncResult sync_codeforces_data(
    const Config& cfg,
    const std::string& handle,
    const SyncOptions& options
) {
    if (handle.empty()) {
        throw ConfigError("Cannot sync Codeforces data: handle is empty");
    }

    CacheDatabase database;
    const auto now = unix_now();
    DataSyncResult result;

    // Problemset cache
    const auto problem_state = database.get_sync_state("problemset");
    const bool problem_state_matches = problem_state && problem_state->api_url == cfg.api_url;

    if (!options.force && problem_state_matches &&
        is_fresh(*problem_state, now, options.problems_max_age_seconds)) {
        spdlog::debug("Using fresh problemset cache ({} problems)", problem_state->item_count);
        result.problems_from_cache = true;
        result.problems_stale = false;
        result.problem_count = problem_state->item_count;
        result.problems_fetched_at = problem_state->fetched_at;
    } else {
        try {
            spdlog::info("Fetching Codeforces problem catalog");
            const auto problems = fetch_problemset(
                cfg.api_url,
                cfg.api_timeout_seconds,
                cfg.api_retries
            );
            const auto fetched_at = unix_now();
            database.replace_problems(problems, cfg.api_url, fetched_at);
            result.problems_from_cache = false;
            result.problems_stale = false;
            result.problem_count = problems.size();
            result.problems_fetched_at = fetched_at;
            spdlog::info("Cached {} problems", problems.size());
        } catch (const std::exception& err) {
            if (problem_state_matches) {
                spdlog::warn(
                    "Failed to refresh problemset: {}; using stale cached data",
                    err.what()
                );
                result.problems_from_cache = true;
                result.problems_stale = true;
                result.problem_count = problem_state->item_count;
                result.problems_fetched_at = problem_state->fetched_at;
            } else {
                throw;
            }
        }
    }

    // User submissions cache
    const auto submission_state = database.get_sync_state("submissions", handle);
    const bool submission_state_matches =
        submission_state && submission_state->api_url == cfg.api_url;

    if (!options.force && submission_state_matches &&
        is_fresh(*submission_state, now, options.submissions_max_age_seconds)) {
        spdlog::debug(
            "Using fresh submissions cache for '{}' ({} submissions)",
            handle,
            submission_state->item_count
        );
        result.submissions_from_cache = true;
        result.submissions_stale = false;
        result.submission_count = submission_state->item_count;
        result.submissions_fetched_at = submission_state->fetched_at;
    } else {
        try {
            spdlog::info("Fetching Codeforces submissions for '{}'", handle);
            const auto submissions = fetch_user_submissions(
                cfg.api_url,
                handle,
                cfg.api_timeout_seconds,
                cfg.api_retries
            );
            const auto fetched_at = unix_now();
            database.replace_submissions(handle, submissions, cfg.api_url, fetched_at);
            result.submissions_from_cache = false;
            result.submissions_stale = false;
            result.submission_count = submissions.size();
            result.submissions_fetched_at = fetched_at;
            spdlog::info("Cached {} submissions for '{}'", submissions.size(), handle);
        } catch (const std::exception& err) {
            if (submission_state_matches) {
                spdlog::warn(
                    "Failed to refresh submissions for '{}': {}; using stale cached data",
                    handle,
                    err.what()
                );
                result.submissions_from_cache = true;
                result.submissions_stale = true;
                result.submission_count = submission_state->item_count;
                result.submissions_fetched_at = submission_state->fetched_at;
            } else {
                throw;
            }
        }
    }

    return result;
}

} // namespace cfrc
