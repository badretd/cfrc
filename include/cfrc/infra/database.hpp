// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/data.hpp"
#include "cfrc/domain/feedback.hpp"
#include "cfrc/domain/recommendation.hpp"
#include "cfrc/domain/session.hpp"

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


    // ---- Session mode ----

    void insert_session(const Session& session);
    void update_session_status(const std::string& id, SessionStatus status);
    void update_session_watcher(const std::string& id, std::int64_t watcher_pid, std::int64_t heartbeat_at);
    void update_session_retention(const std::string& id, RetentionMode retention);
    void update_session_mode(const std::string& id, SessionMode mode);
    void update_session_note(const std::string& id, const std::string& note);
    void delete_session(const std::string& id);
    void finalize_session(
        const std::string& id,
        SessionStatus status,
        std::int64_t ended_at,
        std::int64_t active_seconds,
        std::int64_t idle_seconds
    );
    std::optional<Session> load_session(const std::string& id) const;
    std::optional<Session> find_active_session(const std::string& handle) const;
    std::vector<Session> list_sessions(const std::string& handle, std::size_t limit = 50) const;

    void insert_session_segment(SessionSegment& segment);
    void update_session_segment(const SessionSegment& segment);
    void delete_session_segment(int segment_id);
    void update_session_segment_references(
        const std::string& session_id,
        int from_segment_id,
        int to_segment_id
    );
    void reassign_session_file_range(
        const std::string& session_id,
        int file_id,
        std::int64_t from_ts,
        std::int64_t to_ts,
        int target_segment_id
    );
    void update_session_event_segment(int event_id, int segment_id);
    void update_session_snapshot_segment(int snapshot_id, int segment_id);
    void upsert_session_segment_file(
        int segment_id,
        int file_id,
        std::int64_t start_ts,
        std::optional<std::int64_t> end_ts = std::nullopt
    );
    std::vector<SessionSegment> load_session_segments(const std::string& session_id) const;

    void insert_session_file(SessionFile& file);
    void update_session_file(const SessionFile& file);
    std::vector<SessionFile> load_session_files(const std::string& session_id) const;

    void insert_session_event(SessionEvent& event);
    std::vector<SessionEvent> load_session_events(const std::string& session_id) const;

    void insert_session_snapshot(SessionSnapshot& snapshot);
    std::vector<SessionSnapshot> load_session_snapshots(
        const std::string& session_id,
        bool include_content = false
    ) const;
    std::optional<SessionSnapshot> load_session_snapshot(int id, bool include_content = true) const;
    std::optional<SessionSnapshot> load_latest_session_snapshot(int file_id) const;
    void update_session_snapshot_content(int id, const std::optional<std::string>& content);
    void update_session_snapshot_metadata(const SessionSnapshot& snapshot);
    std::size_t count_session_snapshots(const std::string& session_id) const;

    void upsert_session_submission(const SessionSubmission& submission);
    std::vector<SessionSubmission> load_session_submissions(const std::string& session_id) const;
    std::size_t count_sessions(const std::string& handle) const;
    std::size_t count_session_snapshots_for_handle(const std::string& handle) const;
    std::int64_t session_stored_bytes(const std::string& handle) const;

    std::size_t count_problems() const;
    std::size_t count_submissions(const std::string& handle) const;
    std::size_t count_feedback(const std::string& handle) const;
    std::size_t count_recommendation_history(const std::string& handle) const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace cfrc
