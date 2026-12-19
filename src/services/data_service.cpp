// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/services/data_service.hpp"

#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/database.hpp"

#include <filesystem>
#include <string>

namespace cfrc {

DataStatus get_data_status(
    const Config& cfg,
    const std::string& handle,
    const std::string& config_path
) {
    (void)cfg;
    DataStatus status;
    status.handle = handle;
    status.config_path = config_path;
    status.cache_dir = resolve_cache_dir().string();
    status.database_path = cache_database_path().string();

    CacheDatabase database;
    status.problems = database.count_problems();
    status.submissions = database.count_submissions(handle);
    status.feedback = database.count_feedback(handle);
    status.recommendation_history = database.count_recommendation_history(handle);
    status.sessions = database.count_sessions(handle);
    status.session_snapshots = database.count_session_snapshots_for_handle(handle);
    status.session_storage_bytes = database.session_stored_bytes(handle);

    std::error_code ec;
    status.rating_cache_present = std::filesystem::exists(rating_cache_path(handle), ec);
    return status;
}

void reset_user_recommendations(const std::string& handle) {
    CacheDatabase database;
    database.clear_feedback(handle);
    database.clear_recommendation_history(handle);
}

void delete_user_submissions(const std::string& handle) {
    CacheDatabase database;
    database.delete_user_submissions(handle);
}

void delete_user_feedback(const std::string& handle) {
    CacheDatabase database;
    database.clear_feedback(handle);
}

void delete_user_data(const std::string& handle) {
    CacheDatabase database;
    database.delete_user_data(handle);

    std::error_code ec;
    std::filesystem::remove(rating_cache_path(handle), ec);
}

void clear_all_cache() {
    CacheDatabase database;
    database.clear_all_cache();

    const auto cache_dir = resolve_cache_dir();
    std::error_code ec;
    if (!std::filesystem::exists(cache_dir, ec)) {
        return;
    }
    for (const auto& entry : std::filesystem::directory_iterator(cache_dir, ec)) {
        if (ec) {
            break;
        }
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const std::string filename = entry.path().filename().string();
        if (filename.rfind("rating_", 0) == 0 && entry.path().extension() == ".json") {
            std::error_code remove_ec;
            std::filesystem::remove(entry.path(), remove_ec);
        }
    }
}

} // namespace cfrc
