// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/infra/config.hpp"

#include <cstdint>
#include <string>

namespace cfrc {

struct SyncOptions {
    bool force = false;
    std::int64_t problems_max_age_seconds = 24 * 60 * 60;
    std::int64_t submissions_max_age_seconds = 30 * 60;
};

struct DataSyncResult {
    bool problems_from_cache = false;
    bool problems_stale = false;
    std::size_t problem_count = 0;
    std::int64_t problems_fetched_at = 0;

    bool submissions_from_cache = false;
    bool submissions_stale = false;
    std::size_t submission_count = 0;
    std::int64_t submissions_fetched_at = 0;
};

struct SubmissionSyncResult {
    bool from_cache = false;
    bool stale = false;
    std::size_t count = 0;
    std::int64_t fetched_at = 0;
};

/// Syncs only a user's submissions into SQLite, using the cache when fresh.
SubmissionSyncResult sync_user_submissions(
    const Config& cfg,
    const std::string& handle,
    bool force = false,
    std::int64_t max_age_seconds = 30 * 60
);

/// Syncs the Codeforces problem catalog and user submissions into SQLite.
/// Uses fresh cache data when available and falls back to stale cache on refresh failure.
DataSyncResult sync_codeforces_data(
    const Config& cfg,
    const std::string& handle,
    const SyncOptions& options = {}
);

} // namespace cfrc
