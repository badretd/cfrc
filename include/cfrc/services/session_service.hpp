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

struct SessionStartOptions {
    std::optional<int> contest_id;
    std::string problem_index;
    std::string label;
    std::filesystem::path file_path;
};

struct SessionDetails {
    Session session;
    std::vector<SessionSegment> segments;
    std::vector<SessionFile> files;
    std::vector<SessionEvent> events;
    std::vector<SessionSnapshot> snapshots;
    SessionSummary summary;
};

/// Creates a new active session, initial segment/file rows, start event and snapshot.
Session start_session(
    const Config& cfg,
    const std::string& handle,
    const SessionStartOptions& options
);

/// Runs the foreground polling watcher until Ctrl+C or `session stop`.
/// Finalizes the session before returning.
int watch_session(const Config& cfg, const std::string& session_id);

/// Requests the active session to stop and waits for finalization.
Session stop_session(
    const Config& cfg,
    const std::string& handle = "",
    const std::string& session_id = ""
);

std::optional<Session> active_session(const std::string& handle);
std::optional<Session> get_session(const std::string& id);
std::vector<Session> list_sessions(const std::string& handle, std::size_t limit = 20);

std::optional<SessionDetails> describe_session(const Config& cfg, const std::string& id);
std::optional<SessionDetails> describe_active_session(
    const Config& cfg,
    const std::string& handle
);

/// Captures a manual snapshot of the session's file. Returns false when content is unchanged.
bool snapshot_session(
    const Config& cfg,
    const std::string& session_id,
    std::int64_t now = 0
);

} // namespace cfrc
