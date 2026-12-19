// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/session.hpp"
#include "cfrc/infra/config.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace cfrc {

class SessionError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct SessionMappingOptions {
    std::optional<int> contest_id;
    std::string problem_index;
    std::string label;
    std::vector<std::filesystem::path> files;
};

struct SessionStartOptions {
    // Single-problem shorthand (legacy/phase 1 callers).
    std::optional<int> contest_id;
    std::string problem_index;
    std::string label;
    std::filesystem::path file_path;

    // Explicit multi-problem mappings; when non-empty takes precedence.
    std::vector<SessionMappingOptions> mappings;
};

struct SessionBulkSyncResult {
    std::size_t sessions_updated = 0;
    std::size_t session_submissions = 0;
};

struct FreestyleStartOptions {
    std::filesystem::path path;
    bool single_file = false;
    bool recursive = false;
    bool dry_run = false;
    std::string label;
    std::vector<std::string> extensions;
};


struct SessionDetails {
    Session session;
    std::vector<SessionSegment> segments;
    std::vector<SessionFile> files;
    std::vector<SessionEvent> events;
    std::vector<SessionSnapshot> snapshots;
    std::vector<SessionSubmission> submissions;
    SessionSummary summary;
    SessionSubmissionStats submission_stats;
    SessionTimeline timeline;
};

struct SessionSplitResult {
    SessionDetails details;
    std::size_t proposed_segments = 0;
};

/// Creates a new active session, segment/file rows, start event and start snapshots.
Session start_session(
    const Config& cfg,
    const std::string& handle,
    const SessionStartOptions& options
);

/// Attaches another problem/file mapping to an active session. If the file is
/// already tracked for a different problem, the new mapping becomes the file's
/// active segment from now on.
SessionSegment add_session_mapping(
    const Config& cfg,
    const std::string& session_id,
    const SessionMappingOptions& mapping
);

/// Switches a shared/single tracked file to an existing problem segment from now on.
SessionSegment switch_session_segment(
    const Config& cfg,
    const std::string& session_id,
    std::optional<int> contest_id,
    const std::string& problem_index,
    const std::string& label = "",
    const std::filesystem::path& file_path = {},
    std::int64_t now = 0
);

/// Discovers files for a freestyle session (directory scan or explicit file).
std::vector<std::filesystem::path> discover_freestyle_files(
    const Config& cfg,
    const FreestyleStartOptions& options
);

/// Starts a freestyle session with an unassigned placeholder segment.
Session start_freestyle_session(
    const Config& cfg,
    const std::string& handle,
    const FreestyleStartOptions& options
);

/// Runs the freestyle detection pipeline and updates/proposes segments.
SessionSplitResult split_freestyle_session(
    const Config& cfg,
    const std::string& session_id
);

/// Assigns a file (or a timestamp range of it) to a problem segment.
SessionSegment assign_session_file(
    const Config& cfg,
    const std::string& session_id,
    const std::filesystem::path& file_path,
    std::optional<int> contest_id,
    const std::string& problem_index,
    const std::string& label = "",
    std::optional<std::int64_t> from_ts = std::nullopt,
    std::optional<std::int64_t> to_ts = std::nullopt
);

/// Moves all activity of a file or segment back to the unassigned bucket.
void unassign_session_file(
    const Config& cfg,
    const std::string& session_id,
    const std::optional<std::filesystem::path>& file_path = std::nullopt,
    std::optional<int> segment_id = std::nullopt
);

/// Merges segments into the first given segment.
SessionSegment merge_session_segments(
    const Config& cfg,
    const std::string& session_id,
    const std::vector<int>& segment_ids
);

/// Confirms a proposed segment (used by CLI/TUI review).
SessionSegment confirm_session_segment(
    const Config& cfg,
    const std::string& session_id,
    int segment_id
);

/// Updates a session's free-form note.
void set_session_note(const std::string& session_id, const std::string& note);

/// Runs the foreground polling watcher for all session files until Ctrl+C or
/// `session stop`, then finalizes the session.
int watch_session(const Config& cfg, const std::string& session_id);

/// Spawns a detached background `session __watch` process and records its PID.
std::int64_t spawn_background_watcher(
    const std::string& session_id,
    const std::string& config_path = ""
);

/// Requests the active session to stop, waits for finalization, optionally syncs
/// submissions, and applies retention (including delete).
Session stop_session(
    const Config& cfg,
    const std::string& handle = "",
    const std::string& session_id = "",
    std::optional<RetentionMode> retention = std::nullopt,
    bool sync_before_stop = true
);

std::optional<Session> active_session(const std::string& handle);
std::optional<Session> get_session(const std::string& id);
std::vector<Session> list_sessions(
    const Config& cfg,
    const std::string& handle,
    std::size_t limit = 20
);

std::optional<SessionDetails> describe_session(const Config& cfg, const std::string& id);
std::optional<SessionDetails> describe_active_session(
    const Config& cfg,
    const std::string& handle
);

/// Captures a manual snapshot of all session files. False when nothing changed.
bool snapshot_session(
    const Config& cfg,
    const std::string& session_id,
    std::int64_t now = 0
);

/// Syncs cached Codeforces submissions and links them to session segments.
std::size_t sync_session_submissions(
    const Config& cfg,
    const std::string& session_id,
    bool force_refresh = false
);

/// Links the already-cached submissions for `handle` to every session.
SessionBulkSyncResult sync_all_sessions_from_cached_submissions(
    const Config& cfg,
    const std::string& handle
);

/// Applies retention policy to a session immediately.
void apply_session_retention(
    const Config& cfg,
    const std::string& session_id,
    RetentionMode mode
);

void delete_session(const std::string& session_id);

std::vector<SessionSnapshot> session_snapshots(
    const std::string& session_id,
    bool include_content = false
);

std::optional<SessionSnapshot> session_snapshot(
    int snapshot_id,
    bool include_content = true
);

} // namespace cfrc
