// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/services/session_service.hpp"

#include "cfrc/domain/session.hpp"
#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/database.hpp"
#include "cfrc/infra/file_watcher.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <iomanip>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace cfrc {

namespace {

volatile std::sig_atomic_t g_stop_signal = 0;

void handle_stop_signal(int) {
    g_stop_signal = 1;
}

std::int64_t current_process_id() {
#ifdef _WIN32
    return static_cast<std::int64_t>(_getpid());
#else
    return static_cast<std::int64_t>(getpid());
#endif
}

std::string make_session_id(std::int64_t now) {
    const auto sys_time = std::chrono::system_clock::time_point{std::chrono::seconds{now}};
    const auto day_point = std::chrono::floor<std::chrono::days>(sys_time);
    const std::chrono::year_month_day date{day_point};
    const std::chrono::hh_mm_ss time{sys_time - day_point};
    std::random_device rd;
    const unsigned int random_bits = rd() & 0xFFFFU;
    std::ostringstream out;
    out << "s-" << std::setfill('0') << std::setw(4) << static_cast<int>(date.year())
        << std::setw(2) << static_cast<unsigned>(date.month())
        << std::setw(2) << static_cast<unsigned>(date.day()) << '-'
        << std::setw(2) << time.hours().count()
        << std::setw(2) << time.minutes().count()
        << std::setw(2) << time.seconds().count() << '-'
        << std::hex << std::setw(4) << random_bits;
    return out.str();
}

std::filesystem::path absolute_normalized(const std::filesystem::path& path) {
    std::error_code ec;
    auto absolute = std::filesystem::absolute(path, ec);
    if (ec) {
        throw SessionError("Cannot resolve path " + path.string() + ": " + ec.message());
    }
    return absolute.lexically_normal();
}

int store_snapshot(
    CacheDatabase& database,
    const Config& cfg,
    const Session& session,
    const SessionSegment& segment,
    const SessionFile& file,
    const FileState& state,
    SnapshotTrigger trigger,
    const std::string& label,
    std::int64_t now
) {
    if (!state.exists) {
        return 0;
    }
    const auto latest = database.load_latest_session_snapshot(file.id);
    if (latest && latest->hash == state.hash) {
        return 0;
    }
    if (database.count_session_snapshots(session.id) >=
        static_cast<std::size_t>(cfg.session.max_snapshots)) {
        spdlog::warn(
            "Session {} reached max_snapshots ({}); skipping {} snapshot",
            session.id,
            cfg.session.max_snapshots,
            snapshot_trigger_to_string(trigger)
        );
        return 0;
    }

    SessionSnapshot snapshot;
    snapshot.session_id = session.id;
    snapshot.segment_id = segment.id;
    snapshot.file_id = file.id;
    snapshot.ts = now;
    snapshot.trigger = trigger;
    snapshot.label = label;
    snapshot.hash = state.hash;
    snapshot.size_bytes = state.bytes;
    snapshot.lines = state.lines;
    if (state.bytes <= cfg.session.max_snapshot_bytes) {
        snapshot.content = state.content;
    } else {
        spdlog::warn(
            "Snapshot for {} exceeds max_snapshot_bytes ({}); storing metadata only",
            file.path,
            cfg.session.max_snapshot_bytes
        );
    }
    database.insert_session_snapshot(snapshot);

    SessionEvent snapshot_event;
    snapshot_event.session_id = session.id;
    snapshot_event.segment_id = segment.id;
    snapshot_event.file_id = file.id;
    snapshot_event.file_path = file.path;
    snapshot_event.ts = now;
    snapshot_event.kind = SessionEventKind::Snapshot;
    snapshot_event.bytes = state.bytes;
    snapshot_event.lines = state.lines;
    snapshot_event.snapshot_id = snapshot.id;
    snapshot_event.meta = snapshot_trigger_to_string(trigger);
    database.insert_session_event(snapshot_event);
    return snapshot.id;
}

void record_file_change(
    CacheDatabase& database,
    const Config& cfg,
    const Session& session,
    const SessionSegment& segment,
    SessionFile& file,
    const FileChange& change,
    std::int64_t now
) {
    DiffStats stats;
    std::string meta;
    switch (change.kind) {
    case FileChangeKind::Created:
        stats = compute_diff_stats("", change.after.content);
        meta = "file_created";
        break;
    case FileChangeKind::Deleted:
        stats = compute_diff_stats(change.before.content, "");
        meta = "file_deleted";
        break;
    case FileChangeKind::Modified:
        stats = compute_diff_stats(change.before.content, change.after.content);
        break;
    }
    if (!cfg.session.store_patches) {
        stats.patch.clear();
    }

    SessionEvent event;
    event.session_id = session.id;
    event.segment_id = segment.id;
    event.file_id = file.id;
    event.file_path = file.path;
    event.ts = now;
    event.kind = SessionEventKind::Change;
    event.added_lines = stats.added_lines;
    event.removed_lines = stats.removed_lines;
    event.added_chars = stats.added_chars;
    event.removed_chars = stats.removed_chars;
    event.bytes = change.after.exists ? change.after.bytes : 0;
    event.lines = change.after.exists ? change.after.lines : 0;
    event.patch = stats.patch;
    event.meta = meta;
    database.insert_session_event(event);

    file.last_seen = now;
    if (change.after.exists) {
        file.final_hash = change.after.hash;
        file.end_bytes = change.after.bytes;
        file.end_lines = change.after.lines;
    } else {
        file.final_hash.clear();
        file.end_bytes = 0;
        file.end_lines = 0;
    }
    database.update_session_file(file);

    if (cfg.session.snapshot_on_save && change.after.exists) {
        store_snapshot(
            database,
            cfg,
            session,
            segment,
            file,
            change.after,
            SnapshotTrigger::Save,
            "",
            now
        );
    }
}

void finalize_session_internal(
    const Config& cfg,
    CacheDatabase& database,
    const std::string& session_id,
    SessionStatus final_status
) {
    auto session_opt = database.load_session(session_id);
    if (!session_opt) {
        throw SessionError("Session not found: " + session_id);
    }
    Session session = *session_opt;
    if (session.status == SessionStatus::Completed ||
        session.status == SessionStatus::Interrupted) {
        return;
    }

    const auto segments = database.load_session_segments(session_id);
    auto files = database.load_session_files(session_id);
    const std::int64_t now = std::max(unix_now(), session.started_at);

    for (auto& file : files) {
        std::error_code ec;
        if (!std::filesystem::exists(file.path, ec)) {
            file.active = false;
        }
        FileState state;
        try {
            state = read_file_state(file.path, cfg.session.max_file_bytes);
        } catch (const FileWatcherError& err) {
            spdlog::warn("Could not read {} for end snapshot: {}", file.path, err.what());
            continue;
        }
        if (state.exists && !segments.empty()) {
            store_snapshot(
                database,
                cfg,
                session,
                segments.front(),
                file,
                state,
                SnapshotTrigger::End,
                "",
                now
            );
            file.final_hash = state.hash;
            file.end_bytes = state.bytes;
            file.end_lines = state.lines;
            file.last_seen = std::max(file.last_seen, now);
        }
        database.update_session_file(file);
    }

    const auto events = database.load_session_events(session_id);
    std::vector<std::int64_t> activity_times;
    for (const auto& event : events) {
        if (event.kind == SessionEventKind::Change || event.kind == SessionEventKind::Save) {
            activity_times.push_back(event.ts);
        }
    }
    const auto accounting = compute_time_accounting(
        std::move(activity_times),
        session.started_at,
        now,
        cfg.session.idle_threshold_seconds
    );

    SessionEvent end_event;
    end_event.session_id = session_id;
    if (!segments.empty()) {
        end_event.segment_id = segments.front().id;
    }
    if (!files.empty()) {
        end_event.file_id = files.front().id;
        end_event.file_path = files.front().path;
    }
    end_event.ts = now;
    end_event.kind = SessionEventKind::SessionEnd;
    database.insert_session_event(end_event);
    database.finalize_session(
        session_id,
        final_status,
        now,
        accounting.active_seconds,
        accounting.idle_seconds
    );
}

} // namespace

Session start_session(
    const Config& cfg,
    const std::string& handle,
    const SessionStartOptions& options
) {
    if (handle.empty()) {
        throw SessionError("No Codeforces handle configured. Pass --handle or run `cfrc init`.");
    }
    if (options.file_path.empty()) {
        throw SessionError("Session file path must not be empty");
    }

    const auto path = absolute_normalized(options.file_path);
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
        throw SessionError("Session file path is a directory: " + path.string());
    }
    if (!std::filesystem::exists(path, ec)) {
        const auto parent = path.parent_path();
        if (!parent.empty() && !std::filesystem::exists(parent, ec)) {
            throw SessionError("Parent directory does not exist: " + parent.string());
        }
    }

    CacheDatabase database;
    if (const auto active = database.find_active_session(handle)) {
        throw SessionError(
            "An active session already exists for '" + handle + "': " + active->id +
            ". Stop it first with `cfrc session stop --handle " + handle + "`."
        );
    }

    FileState initial_state;
    try {
        initial_state = read_file_state(path, cfg.session.max_file_bytes);
    } catch (const FileWatcherError& err) {
        throw SessionError(err.what());
    }

    const std::int64_t now = unix_now();
    Session session;
    session.id = make_session_id(now);
    session.handle = handle;
    session.mode = SessionMode::Problem;
    session.label = options.label;
    session.started_at = now;
    session.status = SessionStatus::Active;
    session.retention = cfg.session.default_retention;
    session.watcher_pid = current_process_id();
    session.heartbeat_at = now;
    database.insert_session(session);

    SessionSegment segment;
    segment.session_id = session.id;
    segment.contest_id = options.contest_id;
    if (options.contest_id && !options.problem_index.empty()) {
        segment.problem_index = options.problem_index;
        for (const auto& problem : database.load_problems()) {
            if (problem.contest_id == *options.contest_id &&
                problem.index == options.problem_index) {
                segment.problem_name = problem.name;
                segment.problem_rating = problem.rating;
                segment.problem_tags = problem.tags;
                break;
            }
        }
    }
    segment.label = options.label;
    segment.started_at = now;
    segment.source = "explicit";
    segment.confidence = "high";
    segment.confirmed = true;
    segment.status = "unknown";
    database.insert_session_segment(segment);

    SessionFile file;
    file.session_id = session.id;
    file.segment_id = segment.id;
    file.path = path.string();
    file.language = detect_language(file.path);
    file.first_seen = now;
    file.last_seen = now;
    file.initial_hash = initial_state.exists ? initial_state.hash : "";
    file.final_hash = file.initial_hash;
    file.start_bytes = initial_state.exists ? initial_state.bytes : 0;
    file.end_bytes = file.start_bytes;
    file.end_lines = initial_state.exists ? initial_state.lines : 0;
    file.active = initial_state.exists;
    database.insert_session_file(file);

    SessionEvent start_event;
    start_event.session_id = session.id;
    start_event.segment_id = segment.id;
    start_event.file_id = file.id;
    start_event.file_path = file.path;
    start_event.ts = now;
    start_event.kind = SessionEventKind::SessionStart;
    start_event.bytes = file.start_bytes;
    start_event.lines = file.end_lines;
    database.insert_session_event(start_event);

    if (initial_state.exists) {
        store_snapshot(
            database,
            cfg,
            session,
            segment,
            file,
            initial_state,
            SnapshotTrigger::Start,
            "",
            now
        );
    }

    return session;
}

int watch_session(const Config& cfg, const std::string& session_id) {
    CacheDatabase database;
    auto session_opt = database.load_session(session_id);
    if (!session_opt) {
        throw SessionError("Session not found: " + session_id);
    }
    Session session = *session_opt;
    if (session.status == SessionStatus::Completed ||
        session.status == SessionStatus::Interrupted) {
        throw SessionError(
            "Session " + session_id + " is already " +
            session_status_to_string(session.status)
        );
    }
    if (session.status == SessionStatus::Stopping) {
        finalize_session_internal(cfg, database, session_id, SessionStatus::Completed);
        return 0;
    }

    auto segments = database.load_session_segments(session_id);
    auto files = database.load_session_files(session_id);
    if (segments.empty() || files.empty()) {
        throw SessionError("Session " + session_id + " has no tracked components");
    }
    SessionSegment segment = segments.front();
    SessionFile file = files.front();

    PollingFileWatcher watcher(file.path, cfg.session.max_file_bytes);

    g_stop_signal = 0;
    const auto previous_int = std::signal(SIGINT, handle_stop_signal);
#ifdef SIGTERM
    const auto previous_term = std::signal(SIGTERM, handle_stop_signal);
#endif

    const auto heartbeat_interval = std::chrono::seconds(5);
    auto last_heartbeat = std::chrono::steady_clock::now();
    const auto poll_interval = std::chrono::milliseconds(
        std::max(10, cfg.session.poll_interval_ms)
    );

    auto process_pending_change = [&]() {
        try {
            const auto change = watcher.poll();
            if (!change) {
                return;
            }
            const auto now = std::max(unix_now(), session.started_at);
            record_file_change(database, cfg, session, segment, file, *change, now);
        } catch (const FileWatcherError& err) {
            spdlog::warn("Session watcher: {}", err.what());
        }
    };

    while (true) {
        if (g_stop_signal != 0) {
            spdlog::info("Stop signal received; finalizing session {}", session_id);
            break;
        }
        const auto current = database.load_session(session_id);
        if (!current) {
            throw SessionError("Session disappeared while watching: " + session_id);
        }
        if (current->status == SessionStatus::Completed ||
            current->status == SessionStatus::Interrupted) {
            session = *current;
            break;
        }
        if (current->status == SessionStatus::Stopping) {
            break;
        }
        session = *current;

        process_pending_change();

        const auto now = std::max(unix_now(), session.started_at);
        if (cfg.session.snapshot_interval_minutes > 0) {
            const auto latest = database.load_latest_session_snapshot(file.id);
            const bool dirty = !file.final_hash.empty() &&
                (!latest || latest->hash != file.final_hash);
            const std::int64_t interval_seconds =
                static_cast<std::int64_t>(cfg.session.snapshot_interval_minutes) * 60;
            if (dirty && (!latest || now - latest->ts >= interval_seconds)) {
                if (watcher.current_state().exists) {
                    store_snapshot(
                        database,
                        cfg,
                        session,
                        segment,
                        file,
                        watcher.current_state(),
                        SnapshotTrigger::Interval,
                        "",
                        now
                    );
                }
            }
        }

        const auto steady_now = std::chrono::steady_clock::now();
        if (steady_now - last_heartbeat >= heartbeat_interval) {
            database.update_session_watcher(session_id, current_process_id(), now);
            last_heartbeat = steady_now;
        }
        std::this_thread::sleep_for(poll_interval);
    }

    process_pending_change();
    finalize_session_internal(cfg, database, session_id, SessionStatus::Completed);

    std::signal(SIGINT, previous_int);
#ifdef SIGTERM
    std::signal(SIGTERM, previous_term);
#endif
    return 0;
}

Session stop_session(
    const Config& cfg,
    const std::string& handle,
    const std::string& session_id
) {
    CacheDatabase database;
    Session session;
    if (!session_id.empty()) {
        const auto found = database.load_session(session_id);
        if (!found) {
            throw SessionError("Session not found: " + session_id);
        }
        session = *found;
    } else {
        if (handle.empty()) {
            throw SessionError("Pass --handle or --id to stop a session");
        }
        const auto found = database.find_active_session(handle);
        if (!found) {
            throw SessionError("No active session found for '" + handle + "'");
        }
        session = *found;
    }

    if (session.status == SessionStatus::Completed ||
        session.status == SessionStatus::Interrupted) {
        throw SessionError(
            "Session " + session.id + " is already " +
            session_status_to_string(session.status)
        );
    }

    if (session.status == SessionStatus::Active) {
        database.update_session_status(session.id, SessionStatus::Stopping);
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto current = database.load_session(session.id);
        if (current &&
            (current->status == SessionStatus::Completed ||
             current->status == SessionStatus::Interrupted)) {
            return *current;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    spdlog::warn(
        "Watcher for session {} did not finalize in time; finalizing as interrupted",
        session.id
    );
    finalize_session_internal(cfg, database, session.id, SessionStatus::Interrupted);
    const auto finalized = database.load_session(session.id);
    if (!finalized) {
        throw SessionError("Session not found after finalization: " + session.id);
    }
    return *finalized;
}

std::optional<Session> active_session(const std::string& handle) {
    CacheDatabase database;
    return database.find_active_session(handle);
}

std::optional<Session> get_session(const std::string& id) {
    CacheDatabase database;
    return database.load_session(id);
}

std::vector<Session> list_sessions(const std::string& handle, std::size_t limit) {
    CacheDatabase database;
    return database.list_sessions(handle, limit);
}

std::optional<SessionDetails> describe_session(const Config& cfg, const std::string& id) {
    CacheDatabase database;
    const auto session = database.load_session(id);
    if (!session) {
        return std::nullopt;
    }
    SessionDetails details;
    details.session = *session;
    details.segments = database.load_session_segments(id);
    details.files = database.load_session_files(id);
    details.events = database.load_session_events(id);
    details.snapshots = database.load_session_snapshots(id, false);
    Session summary_session = details.session;
    if (!summary_session.ended_at &&
        (summary_session.status == SessionStatus::Active ||
         summary_session.status == SessionStatus::Stopping)) {
        summary_session.ended_at = std::max(unix_now(), summary_session.started_at);
    }
    details.summary = compute_session_summary(
        summary_session,
        details.events,
        details.files,
        details.snapshots.size(),
        cfg.session.idle_threshold_seconds
    );
    return details;
}

std::optional<SessionDetails> describe_active_session(
    const Config& cfg,
    const std::string& handle
) {
    CacheDatabase database;
    const auto active = database.find_active_session(handle);
    if (!active) {
        return std::nullopt;
    }
    return describe_session(cfg, active->id);
}

bool snapshot_session(
    const Config& cfg,
    const std::string& session_id,
    std::int64_t now
) {
    CacheDatabase database;
    const auto session_opt = database.load_session(session_id);
    if (!session_opt) {
        throw SessionError("Session not found: " + session_id);
    }
    Session session = *session_opt;
    if (session.status == SessionStatus::Completed ||
        session.status == SessionStatus::Interrupted) {
        throw SessionError(
            "Session " + session_id + " is already " +
            session_status_to_string(session.status)
        );
    }
    const auto segments = database.load_session_segments(session_id);
    auto files = database.load_session_files(session_id);
    if (segments.empty() || files.empty()) {
        throw SessionError("Session " + session_id + " has no tracked components");
    }
    const std::int64_t ts = now > 0 ? now : std::max(unix_now(), session.started_at);
    bool stored = false;
    for (auto& file : files) {
        FileState state;
        try {
            state = read_file_state(file.path, cfg.session.max_file_bytes);
        } catch (const FileWatcherError& err) {
            throw SessionError(err.what());
        }
        if (!state.exists) {
            continue;
        }
        if (store_snapshot(
                database,
                cfg,
                session,
                segments.front(),
                file,
                state,
                SnapshotTrigger::Manual,
                "",
                ts) > 0) {
            stored = true;
            file.last_seen = ts;
            file.final_hash = state.hash;
            file.end_bytes = state.bytes;
            file.end_lines = state.lines;
            database.update_session_file(file);
        }
    }
    return stored;
}

} // namespace cfrc
