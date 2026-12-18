// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/data.hpp"
#include "cfrc/domain/feedback.hpp"
#include "cfrc/domain/recommendation.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace cfrc {

class DatabaseError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct SyncState {
    std::string api_url;
    std::int64_t fetched_at = 0;
    std::size_t item_count = 0;
};

struct RecommendationHistoryEntry {
    std::string handle;
    int contest_id = 0;
    std::string problem_index;
    double score = 0.0;
    std::int64_t recommended_at = 0;

    bool operator==(const RecommendationHistoryEntry&) const = default;
};

/// Resolves the SQLite cache database path inside the cache directory.
std::filesystem::path cache_database_path();

class CacheDatabase {
public:
    explicit CacheDatabase(const std::filesystem::path& path = cache_database_path());
    ~CacheDatabase();

    CacheDatabase(const CacheDatabase&) = delete;
    CacheDatabase& operator=(const CacheDatabase&) = delete;
    CacheDatabase(CacheDatabase&&) = delete;
    CacheDatabase& operator=(CacheDatabase&&) = delete;

    /// Replaces the full problem catalog atomically and updates sync metadata.
    void replace_problems(
        const std::vector<Problem>& problems,
        const std::string& api_url,
        std::int64_t fetched_at
    );

    std::vector<Problem> load_problems() const;

    /// Replaces all submissions for `handle` atomically and updates sync metadata.
    void replace_submissions(
        const std::string& handle,
        const std::vector<Submission>& submissions,
        const std::string& api_url,
        std::int64_t fetched_at
    );

    std::vector<Submission> load_submissions(const std::string& handle) const;

    std::optional<SyncState> get_sync_state(
        const std::string& resource,
        const std::string& scope = ""
    ) const;

    /// Appends generated recommendations to recommendation history.
    void record_recommendations(
        const std::string& handle,
        const std::vector<Recommendation>& recommendations,
        std::int64_t recommended_at
    );

    std::vector<RecommendationHistoryEntry> load_recommendation_history(
        const std::string& handle,
        std::size_t limit = 100
    ) const;

    /// Inserts or replaces feedback for a problem.
    void set_feedback(const FeedbackEntry& entry);

    std::optional<FeedbackEntry> get_feedback(
        const std::string& handle,
        int contest_id,
        const std::string& problem_index
    ) const;

    std::vector<FeedbackEntry> load_feedback(const std::string& handle) const;

    bool remove_feedback(
        const std::string& handle,
        int contest_id,
        const std::string& problem_index
    );

    void clear_feedback(const std::string& handle);

    void clear_recommendation_history(const std::string& handle);
    void delete_user_submissions(const std::string& handle);

    /// Deletes submissions, feedback, recommendation history and sync state for a handle.
    void delete_user_data(const std::string& handle);

    /// Deletes all cached problems, submissions, feedback and history.
    void clear_all_cache();

    std::size_t count_problems() const;
    std::size_t count_submissions(const std::string& handle) const;
    std::size_t count_feedback(const std::string& handle) const;
    std::size_t count_recommendation_history(const std::string& handle) const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace cfrc
