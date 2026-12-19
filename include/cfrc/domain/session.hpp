// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cfrc {

enum class SessionMode {
    Problem,
    Multi,
    Freestyle,
};

enum class SessionStatus {
    Active,
    Stopping,
    Completed,
    Interrupted,
};

enum class RetentionMode {
    All,
    Submissions,
    Activity,
    Delete,
};

enum class SnapshotTrigger {
    Start,
    Manual,
    Save,
    Interval,
    Submission,
    End,
};

enum class SessionEventKind {
    SessionStart,
    SessionEnd,
    Change,
    Save,
    IdleStart,
    IdleEnd,
    Snapshot,
    Note,
    Submission,
    Verdict,
};

std::string session_mode_to_string(SessionMode mode);
std::optional<SessionMode> parse_session_mode(std::string_view value);

std::string session_status_to_string(SessionStatus status);
std::optional<SessionStatus> parse_session_status(std::string_view value);

std::string retention_mode_to_string(RetentionMode mode);
std::optional<RetentionMode> parse_retention_mode(std::string_view value);

std::string snapshot_trigger_to_string(SnapshotTrigger trigger);
std::optional<SnapshotTrigger> parse_snapshot_trigger(std::string_view value);

std::string session_event_kind_to_string(SessionEventKind kind);
std::optional<SessionEventKind> parse_session_event_kind(std::string_view value);

struct ProblemRef {
    int contest_id = 0;
    std::string index;

    std::string key() const {
        return std::to_string(contest_id) + "/" + index;
    }

    bool operator==(const ProblemRef&) const = default;
};

/// Parses problem identifiers like "1873E" or "1873/E".
std::optional<ProblemRef> parse_problem_reference(std::string_view raw);

struct Session {
    std::string id;
    std::string handle;
    SessionMode mode = SessionMode::Problem;
    std::string label;
    std::int64_t started_at = 0;
    std::optional<std::int64_t> ended_at;
    SessionStatus status = SessionStatus::Active;
    RetentionMode retention = RetentionMode::All;
    std::string note;
    std::int64_t watcher_pid = 0;
    std::int64_t heartbeat_at = 0;
    std::int64_t active_seconds = 0;
    std::int64_t idle_seconds = 0;
    std::string watch_root;
    bool watch_recursive = false;
    std::vector<std::string> watch_extensions;

    bool operator==(const Session&) const = default;
};

struct SessionSegment {
    int id = 0;
    std::string session_id;
    std::optional<int> contest_id;
    std::string problem_index;
    std::string problem_name;
    std::optional<int> problem_rating;
    std::vector<std::string> problem_tags;
    std::string label;
    std::int64_t started_at = 0;
    std::optional<std::int64_t> ended_at;
    std::string source = "explicit";
    std::string confidence = "high";
    bool confirmed = true;
    std::string status = "unknown";

    bool operator==(const SessionSegment&) const = default;
};

struct SessionFile {
    int id = 0;
    std::string session_id;
    std::optional<int> segment_id;
    std::string path;
    std::string language;
    std::int64_t first_seen = 0;
    std::int64_t last_seen = 0;
    std::string initial_hash;
    std::string final_hash;
    std::int64_t start_bytes = 0;
    std::int64_t end_bytes = 0;
    std::int64_t end_lines = 0;
    bool active = true;

    bool operator==(const SessionFile&) const = default;
};

struct SessionEvent {
    int id = 0;
    std::string session_id;
    std::optional<int> segment_id;
    std::optional<int> file_id;
    std::string file_path;
    std::int64_t ts = 0;
    SessionEventKind kind = SessionEventKind::Change;
    int added_lines = 0;
    int removed_lines = 0;
    int added_chars = 0;
    int removed_chars = 0;
    std::int64_t bytes = 0;
    std::int64_t lines = 0;
    std::string patch;
    std::optional<int> snapshot_id;
    std::optional<int> submission_id;
    std::string meta;

    bool operator==(const SessionEvent&) const = default;
};

struct SessionSnapshot {
    int id = 0;
    std::string session_id;
    std::optional<int> segment_id;
    std::optional<int> file_id;
    std::int64_t ts = 0;
    SnapshotTrigger trigger = SnapshotTrigger::Start;
    std::string label;
    std::string hash;
    std::int64_t size_bytes = 0;
    std::int64_t lines = 0;
    std::optional<std::string> content;
    bool has_content = false;
    std::optional<int> submission_id;

    bool operator==(const SessionSnapshot&) const = default;
};

struct DiffStats {
    int added_lines = 0;
    int removed_lines = 0;
    int added_chars = 0;
    int removed_chars = 0;
    std::int64_t bytes = 0;
    std::int64_t lines = 0;
    std::string patch;

    bool operator==(const DiffStats&) const = default;
};

/// Counts lines using the usual text convention: "a\nb" and "a\nb\n" are both 2 lines.
std::int64_t count_lines(std::string_view content);

/// Computes line/character delta statistics and a compact patch between two file contents.
DiffStats compute_diff_stats(const std::string& old_content, const std::string& new_content);

/// Stable FNV-1a 64-bit content hash rendered as 16 hex digits.
std::string content_hash(std::string_view content);

struct TimeAccounting {
    std::int64_t active_seconds = 0;
    std::int64_t idle_seconds = 0;

    bool operator==(const TimeAccounting&) const = default;
};

/// Splits [started_at, ended_at] into active and idle time based on activity timestamps.
TimeAccounting compute_time_accounting(
    std::vector<std::int64_t> activity_times,
    std::int64_t started_at,
    std::int64_t ended_at,
    std::int64_t idle_threshold_seconds
);

struct SessionSummary {
    std::int64_t duration_seconds = 0;
    std::int64_t active_seconds = 0;
    std::int64_t idle_seconds = 0;
    int edit_count = 0;
    int save_count = 0;
    std::size_t snapshot_count = 0;
    std::int64_t added_lines = 0;
    std::int64_t removed_lines = 0;
    std::int64_t added_chars = 0;
    std::int64_t removed_chars = 0;
    std::int64_t start_bytes = 0;
    std::int64_t end_bytes = 0;
    std::int64_t end_lines = 0;

    bool operator==(const SessionSummary&) const = default;
};

/// Computes summary metrics for a session (all files combined).
SessionSummary compute_session_summary(
    const Session& session,
    const std::vector<SessionEvent>& events,
    const std::vector<SessionFile>& files,
    std::size_t snapshot_count,
    std::int64_t idle_threshold_seconds
);

/// Computes summary metrics scoped to one segment and its files.
SessionSummary compute_segment_summary(
    const SessionSegment& segment,
    const std::vector<SessionEvent>& events,
    const std::vector<SessionFile>& files,
    std::size_t snapshot_count,
    std::int64_t idle_threshold_seconds
);


struct SessionSubmission {
    std::string session_id;
    int submission_id = 0;
    std::optional<int> segment_id;
    std::string verdict;
    std::int64_t creation_time_seconds = 0;
    std::string source = "sync";

    bool solved() const noexcept { return verdict == "OK"; }
    bool operator==(const SessionSubmission&) const = default;
};

struct SessionSubmissionStats {
    int submission_count = 0;
    int ok_count = 0;
    bool solved = false;
    std::optional<std::int64_t> first_submission_offset_seconds;
    std::optional<std::int64_t> last_submission_offset_seconds;
    std::optional<std::int64_t> first_ok_offset_seconds;

    bool operator==(const SessionSubmissionStats&) const = default;
};

SessionSubmissionStats compute_submission_stats(
    const Session& session,
    const std::vector<SessionSubmission>& submissions
);

struct SessionBucket {
    std::int64_t start_time = 0;
    int edits = 0;
    int added_lines = 0;
    int removed_lines = 0;
    int changed_chars = 0;
    bool idle = false;

    bool operator==(const SessionBucket&) const = default;
};

struct SessionMarker {
    std::int64_t timestamp = 0;
    std::string label;
    int id = 0;

    bool operator==(const SessionMarker&) const = default;
};

struct IdleSpan {
    std::int64_t start_time = 0;
    std::int64_t end_time = 0;

    bool operator==(const IdleSpan&) const = default;
};

struct SessionTimeline {
    std::int64_t started_at = 0;
    std::int64_t ended_at = 0;
    std::int64_t bucket_seconds = 10;
    std::vector<SessionBucket> buckets;
    std::vector<SessionMarker> submissions;
    std::vector<SessionMarker> snapshots;
    std::vector<IdleSpan> idle_spans;
};

std::int64_t choose_session_bucket_seconds(std::int64_t duration_seconds);

SessionTimeline build_session_timeline(
    const Session& session,
    const std::vector<SessionEvent>& events,
    const std::vector<SessionSubmission>& submissions,
    const std::vector<SessionSnapshot>& snapshots,
    std::int64_t bucket_seconds = 0,
    std::int64_t idle_threshold_seconds = 120
);

/// Infers a short language label from a file path extension.
std::string detect_language(const std::string& path);

} // namespace cfrc
