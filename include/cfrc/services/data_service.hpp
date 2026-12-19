// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/infra/config.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace cfrc {

struct DataStatus {
    std::string handle;
    std::string config_path;
    std::string cache_dir;
    std::string database_path;
    std::size_t problems = 0;
    std::size_t submissions = 0;
    std::size_t feedback = 0;
    std::size_t recommendation_history = 0;
    std::size_t sessions = 0;
    std::size_t session_snapshots = 0;
    std::int64_t session_storage_bytes = 0;
    bool rating_cache_present = false;
};

DataStatus get_data_status(
    const Config& cfg,
    const std::string& handle,
    const std::string& config_path
);

/// Clears feedback and recommendation history for a handle.
void reset_user_recommendations(const std::string& handle);

void delete_user_submissions(const std::string& handle);

void delete_user_feedback(const std::string& handle);

/// Deletes cached user data and rating cache file for a handle.
void delete_user_data(const std::string& handle);

/// Deletes all cached problems, submissions, feedback, history and rating cache files.
void clear_all_cache();

} // namespace cfrc
