// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/services/session_service.hpp"

#include "cfrc/domain/session.hpp"
#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/database.hpp"
#include "cfrc/infra/file_watcher.hpp"
#include "cfrc/services/sync_service.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <unistd.h>
#else
#include <fcntl.h>
#include <limits.h>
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

std::string current_executable_path() {
    if (const char* override_path = std::getenv("CFRC_EXE_PATH");
        override_path != nullptr && *override_path != '\0') {
        return override_path;
    }
#ifdef _WIN32
    char buffer[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameA(nullptr, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return {};
    }
    return std::string(buffer, length);
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buffer(size, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
        return {};
    }
    buffer.resize(std::strlen(buffer.c_str()));
    return buffer;
#elif defined(__linux__)
    char buffer[PATH_MAX] = {};
    const ssize_t length = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (length <= 0) {
        return {};
    }
    buffer[length] = '\0';
    return std::string(buffer);
#else
    return {};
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

bool session_is_stale(const Config& cfg, const Session& session, std::int64_t now) {
    if (session.status != SessionStatus::Active &&
        session.status != SessionStatus::Stopping) {
        return false;
    }
    const std::int64_t liveness = session.heartbeat_at > 0
        ? session.heartbeat_at
        : session.started_at;
    return now - liveness > static_cast<std::int64_t>(cfg.session.watcher_timeout_seconds);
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
    if (latest && latest->hash == state.hash && latest->segment_id &&
        *latest->segment_id == segment.id) {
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
    snapshot.has_content = snapshot.content.has_value();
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
    SessionSegment& segment,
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

    segment.ended_at = std::max(segment.ended_at.value_or(segment.started_at), now);
    database.update_session_segment(segment);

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

    auto segments = database.load_session_segments(session_id);
    auto files = database.load_session_files(session_id);
    std::map<int, SessionSegment> segments_by_id;
    for (const auto& segment : segments) {
        segments_by_id.emplace(segment.id, segment);
    }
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
        if (state.exists) {
            SessionSegment* segment = nullptr;
            if (file.segment_id) {
                const auto seg_it = segments_by_id.find(*file.segment_id);
                if (seg_it != segments_by_id.end()) {
                    segment = &seg_it->second;
                }
            }
            if (segment == nullptr && !segments.empty()) {
                segment = &segments.front();
            }
            if (segment != nullptr) {
                store_snapshot(
                    database,
                    cfg,
                    session,
                    *segment,
                    file,
                    state,
                    SnapshotTrigger::End,
                    "",
                    now
                );
            }
            if (state.hash != file.final_hash) {
                file.last_seen = std::max(file.last_seen, now);
            }
            file.final_hash = state.hash;
            file.end_bytes = state.bytes;
            file.end_lines = state.lines;
        }
        database.update_session_file(file);
        if (file.segment_id) {
            const auto seg_it = segments_by_id.find(*file.segment_id);
            if (seg_it != segments_by_id.end()) {
                seg_it->second.ended_at = std::max(
                    seg_it->second.ended_at.value_or(seg_it->second.started_at),
                    file.last_seen
                );
            }
        }
    }
    for (const auto& [id, segment] : segments_by_id) {
        (void)id;
        database.update_session_segment(segment);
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

struct MappingGroup {
    std::optional<int> contest_id;
    std::string problem_index;
    std::string label;
    std::vector<std::filesystem::path> paths;
    std::vector<FileState> states;
};

std::string mapping_group_key(
    const std::optional<int>& contest_id,
    const std::string& problem_index,
    const std::string& label
) {
    if (contest_id && !problem_index.empty()) {
        return "problem:" + std::to_string(*contest_id) + "/" + problem_index;
    }
    if (!label.empty()) {
        return "label:" + label;
    }
    return "freeform:";
}

std::vector<MappingGroup> build_mapping_groups(
    const SessionStartOptions& options,
    std::int64_t max_file_bytes
) {
    std::vector<SessionMappingOptions> mappings = options.mappings;
    if (mappings.empty()) {
        SessionMappingOptions legacy;
        legacy.contest_id = options.contest_id;
        legacy.problem_index = options.problem_index;
        legacy.label = options.label;
        if (!options.file_path.empty()) {
            legacy.files.push_back(options.file_path);
        }
        mappings.push_back(std::move(legacy));
    }

    std::vector<MappingGroup> groups;
    std::unordered_map<std::string, std::size_t> group_by_key;

    for (const auto& mapping : mappings) {
        if (mapping.files.empty()) {
            throw SessionError("Each session mapping must include at least one file");
        }
        const std::string key = mapping_group_key(
            mapping.contest_id,
            mapping.problem_index,
            mapping.label
        );
        std::size_t group_index = 0;
        const auto existing = group_by_key.find(key);
        if (existing == group_by_key.end()) {
            group_index = groups.size();
            MappingGroup group;
            group.contest_id = mapping.contest_id;
            group.problem_index = mapping.problem_index;
            group.label = mapping.label;
            groups.push_back(std::move(group));
            group_by_key.emplace(key, group_index);
        } else {
            group_index = existing->second;
        }

        for (const auto& raw_path : mapping.files) {
            if (raw_path.empty()) {
                throw SessionError("Session file path must not be empty");
            }
            const auto path = absolute_normalized(raw_path);
            const std::string normalized = path.string();
            bool duplicate_in_group = false;
            for (const auto& existing_path : groups[group_index].paths) {
                if (existing_path.string() == normalized) {
                    duplicate_in_group = true;
                    break;
                }
            }
            if (duplicate_in_group) {
                continue;
            }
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
            groups[group_index].paths.push_back(path);
        }
    }

    // Read/validate all files before creating any session rows.
    for (auto& group : groups) {
        for (const auto& path : group.paths) {
            try {
                group.states.push_back(read_file_state(path, max_file_bytes));
            } catch (const FileWatcherError& err) {
                throw SessionError(err.what());
            }
        }
    }
    return groups;
}

std::optional<SessionSegment> find_segment_for_file(
    const SessionFile& file,
    const std::map<int, SessionSegment>& segments_by_id,
    const std::vector<SessionSegment>& segments
) {
    if (file.segment_id) {
        const auto it = segments_by_id.find(*file.segment_id);
        if (it != segments_by_id.end()) {
            return it->second;
        }
    }
    if (!segments.empty()) {
        return segments.front();
    }
    return std::nullopt;
}

void post_process_session(
    const Config& cfg,
    const std::string& session_id,
    std::optional<RetentionMode> retention_override,
    bool sync_before_stop
) {
    CacheDatabase database;
    const auto session = database.load_session(session_id);
    if (!session) {
        return;
    }
    if (sync_before_stop && cfg.session.auto_sync_on_stop) {
        try {
            sync_session_submissions(cfg, session_id, false);
        } catch (const std::exception& err) {
            spdlog::warn("Automatic session submission sync failed: {}", err.what());
        }
    }
    const RetentionMode mode = retention_override.value_or(session->retention);
    apply_session_retention(cfg, session_id, mode);
}

std::string quote_windows_arg(const std::string& value) {
    std::string result = "\"";
    for (char ch : value) {
        if (ch == '"') {
            result += "\\\"";
        } else {
            result += ch;
        }
    }
    result += '"';
    return result;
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

    const auto groups = build_mapping_groups(options, cfg.session.max_file_bytes);
    CacheDatabase database;
    if (const auto active = database.find_active_session(handle)) {
        const std::int64_t now = unix_now();
        if (session_is_stale(cfg, *active, now)) {
            spdlog::warn(
                "Recovering stale session {} (last heartbeat {})",
                active->id,
                active->heartbeat_at
            );
            finalize_session_internal(cfg, database, active->id, SessionStatus::Interrupted);
        } else {
            throw SessionError(
                "An active session already exists for '" + handle + "': " + active->id +
                ". Stop it first with `cfrc session stop --handle " + handle + "`."
            );
        }
    }

    const std::int64_t now = unix_now();
    Session session;
    session.id = make_session_id(now);
    session.handle = handle;
    session.mode = groups.size() > 1 ? SessionMode::Multi : SessionMode::Problem;
    session.label = options.label;
    session.started_at = now;
    session.status = SessionStatus::Active;
    session.retention = cfg.session.default_retention;
    session.watcher_pid = current_process_id();
    session.heartbeat_at = now;
    database.insert_session(session);

    const auto problems = database.load_problems();
    std::vector<SessionSegment> created_segments;
    std::vector<SessionFile> created_files;
    std::unordered_map<std::string, std::size_t> file_by_path;
    struct PendingStartSnapshot {
        std::size_t file_index = 0;
        SessionSegment segment;
        FileState state;
    };
    std::vector<PendingStartSnapshot> start_snapshots;

    for (const auto& group : groups) {
        SessionSegment segment;
        segment.session_id = session.id;
        segment.contest_id = group.contest_id;
        if (group.contest_id && !group.problem_index.empty()) {
            segment.problem_index = group.problem_index;
            for (const auto& problem : problems) {
                if (problem.contest_id == *group.contest_id &&
                    problem.index == group.problem_index) {
                    segment.problem_name = problem.name;
                    segment.problem_rating = problem.rating;
                    segment.problem_tags = problem.tags;
                    break;
                }
            }
        }
        segment.label = group.label;
        segment.started_at = now;
        segment.source = "explicit";
        segment.confidence = "high";
        segment.confirmed = true;
        segment.status = "unknown";
        database.insert_session_segment(segment);
        created_segments.push_back(segment);
    }

    for (std::size_t gi = 0; gi < groups.size(); ++gi) {
        const auto& group = groups[gi];
        const auto& segment = created_segments[gi];
        for (std::size_t fi = 0; fi < group.paths.size(); ++fi) {
            const auto& path = group.paths[fi];
            const auto& state = group.states[fi];
            const std::string path_string = path.string();
            const auto existing = file_by_path.find(path_string);
            std::size_t file_index = 0;
            if (existing == file_by_path.end()) {
                SessionFile file;
                file.session_id = session.id;
                file.segment_id = segment.id;
                file.path = path_string;
                file.language = detect_language(file.path);
                file.first_seen = now;
                file.last_seen = now;
                file.initial_hash = state.exists ? state.hash : "";
                file.final_hash = file.initial_hash;
                file.start_bytes = state.exists ? state.bytes : 0;
                file.end_bytes = file.start_bytes;
                file.end_lines = state.exists ? state.lines : 0;
                file.active = state.exists;
                database.insert_session_file(file);
                file_index = created_files.size();
                created_files.push_back(file);
                file_by_path.emplace(path_string, file_index);
                start_snapshots.push_back(PendingStartSnapshot{file_index, segment, state});
            } else {
                file_index = existing->second;
            }
            database.upsert_session_segment_file(
                segment.id,
                created_files[file_index].id,
                now
            );
        }
    }

    SessionEvent start_event;
    start_event.session_id = session.id;
    if (created_segments.size() == 1) {
        start_event.segment_id = created_segments.front().id;
    }
    if (created_files.size() == 1) {
        start_event.file_id = created_files.front().id;
        start_event.file_path = created_files.front().path;
        start_event.bytes = created_files.front().start_bytes;
        start_event.lines = created_files.front().end_lines;
    }
    start_event.ts = now;
    start_event.kind = SessionEventKind::SessionStart;
    database.insert_session_event(start_event);

    for (const auto& pending : start_snapshots) {
        if (!pending.state.exists) {
            continue;
        }
        store_snapshot(
            database,
            cfg,
            session,
            pending.segment,
            created_files[pending.file_index],
            pending.state,
            SnapshotTrigger::Start,
            "",
            now
        );
    }

    return session;
}

SessionSegment add_session_mapping(
    const Config& cfg,
    const std::string& session_id,
    const SessionMappingOptions& mapping
) {
    if (mapping.files.empty()) {
        throw SessionError("Mapping must include at least one file");
    }
    CacheDatabase database;
    const auto session_opt = database.load_session(session_id);
    if (!session_opt) {
        throw SessionError("Session not found: " + session_id);
    }
    Session session = *session_opt;
    if (session.status != SessionStatus::Active) {
        throw SessionError(
            "Session " + session_id + " is not active (" +
            session_status_to_string(session.status) + ")"
        );
    }
    const std::int64_t now = unix_now();
    if (session_is_stale(cfg, session, now)) {
        finalize_session_internal(cfg, database, session_id, SessionStatus::Interrupted);
        throw SessionError(
            "Session " + session_id + " was stale and has been finalized as interrupted"
        );
    }

    auto files = database.load_session_files(session_id);
    std::unordered_map<std::string, std::size_t> file_by_path;
    for (std::size_t i = 0; i < files.size(); ++i) {
        file_by_path.emplace(files[i].path, i);
    }

    struct PreparedFile {
        std::filesystem::path path;
        bool existing = false;
        std::size_t existing_index = 0;
        FileState state;
    };
    std::vector<PreparedFile> prepared;
    std::set<std::string> mapping_paths;
    for (const auto& raw_path : mapping.files) {
        if (raw_path.empty()) {
            throw SessionError("Session file path must not be empty");
        }
        const auto path = absolute_normalized(raw_path);
        const std::string normalized = path.string();
        if (!mapping_paths.insert(normalized).second) {
            continue;
        }
        const auto existing = file_by_path.find(normalized);
        if (existing != file_by_path.end()) {
            prepared.push_back(PreparedFile{path, true, existing->second, FileState{}});
            continue;
        }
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
        FileState state;
        try {
            state = read_file_state(path, cfg.session.max_file_bytes);
        } catch (const FileWatcherError& err) {
            throw SessionError(err.what());
        }
        prepared.push_back(PreparedFile{path, false, 0, std::move(state)});
    }

    const auto problems = database.load_problems();
    const std::string key = mapping_group_key(
        mapping.contest_id,
        mapping.problem_index,
        mapping.label
    );
    auto segments = database.load_session_segments(session_id);
    SessionSegment target_segment;
    bool found = false;
    for (const auto& segment : segments) {
        if (mapping_group_key(segment.contest_id, segment.problem_index, segment.label) == key) {
            target_segment = segment;
            found = true;
            break;
        }
    }
    if (!found) {
        target_segment = SessionSegment{};
        target_segment.session_id = session_id;
        target_segment.contest_id = mapping.contest_id;
        if (mapping.contest_id && !mapping.problem_index.empty()) {
            target_segment.problem_index = mapping.problem_index;
            for (const auto& problem : problems) {
                if (problem.contest_id == *mapping.contest_id &&
                    problem.index == mapping.problem_index) {
                    target_segment.problem_name = problem.name;
                    target_segment.problem_rating = problem.rating;
                    target_segment.problem_tags = problem.tags;
                    break;
                }
            }
        }
        target_segment.label = mapping.label;
        target_segment.started_at = now;
        target_segment.source = "explicit";
        target_segment.confidence = "high";
        target_segment.confirmed = true;
        target_segment.status = "unknown";
        database.insert_session_segment(target_segment);
        segments.push_back(target_segment);
    }

    if (segments.size() > 1 && session.mode == SessionMode::Problem) {
        session.mode = SessionMode::Multi;
        database.update_session_mode(session.id, session.mode);
    }

    for (const auto& entry : prepared) {
        if (entry.existing) {
            auto& file = files[entry.existing_index];
            database.upsert_session_segment_file(target_segment.id, file.id, now);
            if (!file.segment_id || *file.segment_id != target_segment.id) {
                file.segment_id = target_segment.id;
                database.update_session_file(file);
                SessionEvent switch_event;
                switch_event.session_id = session_id;
                switch_event.segment_id = target_segment.id;
                switch_event.file_id = file.id;
                switch_event.file_path = file.path;
                switch_event.ts = now;
                switch_event.kind = SessionEventKind::Note;
                switch_event.meta = "segment_switched";
                database.insert_session_event(switch_event);
                FileState state;
                try {
                    state = read_file_state(file.path, cfg.session.max_file_bytes);
                } catch (const FileWatcherError& err) {
                    spdlog::warn("Could not snapshot switched file {}: {}", file.path, err.what());
                    continue;
                }
                if (state.exists) {
                    store_snapshot(
                        database,
                        cfg,
                        session,
                        target_segment,
                        file,
                        state,
                        SnapshotTrigger::Manual,
                        "switch",
                        now
                    );
                }
            }
            continue;
        }

        SessionFile file;
        file.session_id = session_id;
        file.segment_id = target_segment.id;
        file.path = entry.path.string();
        file.language = detect_language(file.path);
        file.first_seen = now;
        file.last_seen = now;
        file.initial_hash = entry.state.exists ? entry.state.hash : "";
        file.final_hash = file.initial_hash;
        file.start_bytes = entry.state.exists ? entry.state.bytes : 0;
        file.end_bytes = file.start_bytes;
        file.end_lines = entry.state.exists ? entry.state.lines : 0;
        file.active = entry.state.exists;
        database.insert_session_file(file);
        database.upsert_session_segment_file(target_segment.id, file.id, now);

        SessionEvent added_event;
        added_event.session_id = session_id;
        added_event.segment_id = target_segment.id;
        added_event.file_id = file.id;
        added_event.file_path = file.path;
        added_event.ts = now;
        added_event.kind = SessionEventKind::Note;
        added_event.bytes = file.start_bytes;
        added_event.lines = file.end_lines;
        added_event.meta = "file_added";
        database.insert_session_event(added_event);

        if (entry.state.exists) {
            store_snapshot(
                database,
                cfg,
                session,
                target_segment,
                file,
                entry.state,
                SnapshotTrigger::Start,
                "",
                now
            );
        }
    }

    return target_segment;
}

SessionSegment switch_session_segment(
    const Config& cfg,
    const std::string& session_id,
    std::optional<int> contest_id,
    const std::string& problem_index,
    const std::string& label,
    const std::filesystem::path& file_path,
    std::int64_t now
) {
    CacheDatabase database;
    const auto session_opt = database.load_session(session_id);
    if (!session_opt) {
        throw SessionError("Session not found: " + session_id);
    }
    Session session = *session_opt;
    if (session.status != SessionStatus::Active) {
        throw SessionError(
            "Session " + session_id + " is not active (" +
            session_status_to_string(session.status) + ")"
        );
    }
    const std::int64_t ts = now > 0 ? now : unix_now();
    if (session_is_stale(cfg, session, ts)) {
        finalize_session_internal(cfg, database, session_id, SessionStatus::Interrupted);
        throw SessionError(
            "Session " + session_id + " was stale and has been finalized as interrupted"
        );
    }
    const auto segments = database.load_session_segments(session_id);
    const std::string key = mapping_group_key(contest_id, problem_index, label);
    std::optional<SessionSegment> target;
    for (const auto& segment : segments) {
        if (mapping_group_key(segment.contest_id, segment.problem_index, segment.label) == key) {
            target = segment;
            break;
        }
    }
    if (!target) {
        throw SessionError(
            "No segment found for the requested problem; add it first with `cfrc session add`"
        );
    }

    auto files = database.load_session_files(session_id);
    if (files.empty()) {
        throw SessionError("Session " + session_id + " has no tracked files");
    }
    SessionFile* selected_file = nullptr;
    if (!file_path.empty()) {
        const std::string wanted = absolute_normalized(file_path).string();
        for (auto& file : files) {
            if (file.path == wanted) {
                selected_file = &file;
                break;
            }
        }
        if (selected_file == nullptr) {
            throw SessionError("File is not tracked by this session: " + wanted);
        }
    } else if (files.size() == 1) {
        selected_file = &files.front();
    } else {
        throw SessionError(
            "Session tracks multiple files; pass --file to choose which file to switch"
        );
    }

    database.upsert_session_segment_file(target->id, selected_file->id, ts);
    if (selected_file->segment_id && *selected_file->segment_id == target->id) {
        return *target;
    }
    selected_file->segment_id = target->id;
    database.update_session_file(*selected_file);

    SessionEvent switch_event;
    switch_event.session_id = session_id;
    switch_event.segment_id = target->id;
    switch_event.file_id = selected_file->id;
    switch_event.file_path = selected_file->path;
    switch_event.ts = ts;
    switch_event.kind = SessionEventKind::Note;
    switch_event.meta = "segment_switched";
    database.insert_session_event(switch_event);

    FileState state;
    try {
        state = read_file_state(selected_file->path, cfg.session.max_file_bytes);
    } catch (const FileWatcherError& err) {
        spdlog::warn("Could not snapshot switched file {}: {}", selected_file->path, err.what());
        return *target;
    }
    if (state.exists) {
        store_snapshot(
            database,
            cfg,
            session,
            *target,
            *selected_file,
            state,
            SnapshotTrigger::Manual,
            "switch",
            ts
        );
    }
    return *target;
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

    auto initial_segments = database.load_session_segments(session_id);
    auto initial_files = database.load_session_files(session_id);
    if (initial_segments.empty() || initial_files.empty()) {
        throw SessionError("Session " + session_id + " has no tracked components");
    }

    struct WatchedEntry {
        SessionFile file;
        std::unique_ptr<PollingFileWatcher> watcher;
    };
    std::map<int, WatchedEntry> watched;

    auto ensure_watchers = [&](const std::vector<SessionFile>& files) {
        for (const auto& file : files) {
            auto it = watched.find(file.id);
            if (it == watched.end()) {
                try {
                    auto watcher = std::make_unique<PollingFileWatcher>(
                        file.path,
                        cfg.session.max_file_bytes
                    );
                    watched.emplace(file.id, WatchedEntry{file, std::move(watcher)});
                } catch (const FileWatcherError& err) {
                    spdlog::warn("Cannot watch {}: {}", file.path, err.what());
                }
            } else {
                it->second.file = file;
            }
        }
    };
    ensure_watchers(initial_files);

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

    auto poll_all = [&]() {
        const auto files = database.load_session_files(session_id);
        const auto segments = database.load_session_segments(session_id);
        std::map<int, SessionSegment> segments_by_id;
        for (const auto& segment : segments) {
            segments_by_id.emplace(segment.id, segment);
        }
        ensure_watchers(files);
        for (auto& file : files) {
            auto it = watched.find(file.id);
            if (it == watched.end() || !it->second.watcher) {
                continue;
            }
            auto& entry = it->second;
            entry.file = file;
            try {
                const auto change = entry.watcher->poll();
                if (!change) {
                    continue;
                }
                const auto segment = find_segment_for_file(
                    entry.file,
                    segments_by_id,
                    segments
                );
                if (!segment) {
                    continue;
                }
                SessionSegment working_segment = *segment;
                const auto now = std::max(unix_now(), session.started_at);
                record_file_change(
                    database,
                    cfg,
                    session,
                    working_segment,
                    entry.file,
                    *change,
                    now
                );
                segments_by_id[working_segment.id] = working_segment;
            } catch (const FileWatcherError& err) {
                spdlog::warn("Session watcher: {}", err.what());
            }
        }
    };

    auto interval_snapshots = [&]() {
        if (cfg.session.snapshot_interval_minutes <= 0) {
            return;
        }
        const auto files = database.load_session_files(session_id);
        const auto segments = database.load_session_segments(session_id);
        std::map<int, SessionSegment> segments_by_id;
        for (const auto& segment : segments) {
            segments_by_id.emplace(segment.id, segment);
        }
        const auto now = std::max(unix_now(), session.started_at);
        const std::int64_t interval_seconds =
            static_cast<std::int64_t>(cfg.session.snapshot_interval_minutes) * 60;
        for (const auto& file : files) {
            auto it = watched.find(file.id);
            if (it == watched.end()) {
                continue;
            }
            auto& entry = it->second;
            entry.file = file;
            const auto latest = database.load_latest_session_snapshot(file.id);
            const bool dirty = !file.final_hash.empty() &&
                (!latest || latest->hash != file.final_hash);
            if (!dirty || (latest && now - latest->ts < interval_seconds)) {
                continue;
            }
            if (!entry.watcher || !entry.watcher->current_state().exists) {
                continue;
            }
            const auto segment = find_segment_for_file(file, segments_by_id, segments);
            if (!segment) {
                continue;
            }
            store_snapshot(
                database,
                cfg,
                session,
                *segment,
                file,
                entry.watcher->current_state(),
                SnapshotTrigger::Interval,
                "",
                now
            );
        }
    };

    bool stopped_by_signal = false;
    while (true) {
        if (g_stop_signal != 0) {
            stopped_by_signal = true;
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

        poll_all();
        interval_snapshots();

        const auto steady_now = std::chrono::steady_clock::now();
        if (steady_now - last_heartbeat >= heartbeat_interval) {
            database.update_session_watcher(session_id, current_process_id(), unix_now());
            last_heartbeat = steady_now;
        }
        std::this_thread::sleep_for(poll_interval);
    }

    poll_all();
    finalize_session_internal(cfg, database, session_id, SessionStatus::Completed);

    std::signal(SIGINT, previous_int);
#ifdef SIGTERM
    std::signal(SIGTERM, previous_term);
#endif

    if (stopped_by_signal) {
        post_process_session(cfg, session_id, std::nullopt, true);
    }
    return 0;
}

std::int64_t spawn_background_watcher(
    const std::string& session_id,
    const std::string& config_path
) {
    CacheDatabase database;
    const auto session = database.load_session(session_id);
    if (!session) {
        throw SessionError("Session not found: " + session_id);
    }
    if (session->status != SessionStatus::Active) {
        throw SessionError(
            "Session " + session_id + " is not active (" +
            session_status_to_string(session->status) + ")"
        );
    }

    const std::string exe = current_executable_path();
    if (exe.empty()) {
        throw SessionError("Could not determine the cfrc executable path for background watcher");
    }
    std::vector<std::string> args;
    args.push_back(exe);
    args.push_back("-q");
    if (!config_path.empty()) {
        args.push_back("-c");
        args.push_back(config_path);
    }
    args.push_back("session");
    args.push_back("__watch");
    args.push_back("--id");
    args.push_back(session_id);

    std::int64_t pid = 0;
#ifdef _WIN32
    std::string command_line;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (i > 0) {
            command_line += ' ';
        }
        command_line += quote_windows_arg(args[i]);
    }
    std::vector<char> mutable_cmd(command_line.begin(), command_line.end());
    mutable_cmd.push_back('\0');
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const BOOL ok = CreateProcessA(
        exe.c_str(),
        mutable_cmd.data(),
        nullptr,
        nullptr,
        FALSE,
        DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP,
        nullptr,
        nullptr,
        &startup,
        &process
    );
    if (!ok) {
        throw SessionError("Failed to spawn background watcher process");
    }
    pid = static_cast<std::int64_t>(process.dwProcessId);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
#else
    const pid_t child = fork();
    if (child < 0) {
        throw SessionError("Failed to fork background watcher process");
    }
    if (child == 0) {
        setsid();
        const int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) {
                close(devnull);
            }
        }
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (auto& arg : args) {
            argv.push_back(arg.data());
        }
        argv.push_back(nullptr);
        if (exe.find('/') != std::string::npos) {
            execv(exe.c_str(), argv.data());
        } else {
            execvp(exe.c_str(), argv.data());
        }
        _exit(127);
    }
    pid = static_cast<std::int64_t>(child);
#endif

    database.update_session_watcher(session_id, pid, unix_now());
    return pid;
}

void delete_session(const std::string& session_id) {
    CacheDatabase database;
    database.delete_session(session_id);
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
    std::map<int, SessionSegment> segments_by_id;
    for (const auto& segment : segments) {
        segments_by_id.emplace(segment.id, segment);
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
        const auto segment = find_segment_for_file(file, segments_by_id, segments);
        if (!segment) {
            continue;
        }
        if (store_snapshot(
                database,
                cfg,
                session,
                *segment,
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

namespace {

std::size_t link_session_submissions(
    CacheDatabase& database,
    const Config& cfg,
    const Session& session,
    const std::vector<Submission>& cached_submissions
) {
    const std::string& session_id = session.id;
    auto segments = database.load_session_segments(session_id);
    if (segments.empty()) {
        return 0;
    }
    auto files = database.load_session_files(session_id);
    std::map<int, std::string> file_paths;
    for (const auto& file : files) {
        file_paths.emplace(file.id, file.path);
    }

    auto existing_submissions = database.load_session_submissions(session_id);
    std::set<int> existing_submission_ids;
    for (const auto& submission : existing_submissions) {
        existing_submission_ids.insert(submission.submission_id);
    }
    auto existing_events = database.load_session_events(session_id);
    std::set<int> emitted_submission_events;
    for (const auto& event : existing_events) {
        if (event.kind == SessionEventKind::Submission && event.submission_id) {
            emitted_submission_events.insert(*event.submission_id);
        }
    }

    auto snapshots = database.load_session_snapshots(session_id, false);
    std::map<int, int> snapshot_file_segment;
    for (const auto& snapshot : snapshots) {
        if (snapshot.file_id && snapshot.segment_id) {
            snapshot_file_segment[*snapshot.file_id] = *snapshot.segment_id;
        }
    }

    const std::int64_t grace = cfg.session.sync_grace_seconds;
    const std::int64_t window_start = session.started_at - grace;
    const std::int64_t window_end = session.ended_at.value_or(unix_now()) + grace;

    std::map<int, SessionSegment> segment_updates;
    for (const auto& submission : cached_submissions) {
        if (submission.creation_time_seconds < window_start ||
            submission.creation_time_seconds > window_end) {
            continue;
        }
        std::vector<SessionSegment> matching_segments;
        for (const auto& segment : segments) {
            if (segment.contest_id && !segment.problem_index.empty() &&
                *segment.contest_id == submission.contest_id &&
                segment.problem_index == submission.problem_index) {
                matching_segments.push_back(segment);
            }
        }
        if (matching_segments.empty()) {
            continue;
        }
        SessionSegment matched = matching_segments.front();
        if (matching_segments.size() > 1) {
            bool found_preceding = false;
            for (const auto& candidate : matching_segments) {
                if (candidate.started_at <= submission.creation_time_seconds) {
                    if (!found_preceding ||
                        candidate.started_at > matched.started_at) {
                        matched = candidate;
                        found_preceding = true;
                    }
                }
            }
        }

        SessionSubmission link;
        link.session_id = session_id;
        link.submission_id = submission.id;
        link.segment_id = matched.id;
        link.verdict = submission.verdict;
        link.creation_time_seconds = submission.creation_time_seconds;
        link.source = "sync";
        database.upsert_session_submission(link);

        auto update_it = segment_updates.find(matched.id);
        if (update_it == segment_updates.end()) {
            update_it = segment_updates.emplace(matched.id, matched).first;
        }
        auto& seg = update_it->second;
        seg.ended_at = std::max(
            seg.ended_at.value_or(seg.started_at),
            submission.creation_time_seconds
        );
        if (submission.verdict == "OK") {
            seg.status = "solved";
        } else if (seg.status != "solved") {
            seg.status = "unsolved";
        }

        if (existing_submission_ids.count(submission.id) != 0 &&
            emitted_submission_events.count(submission.id) != 0) {
            continue;
        }

        // Associate nearest snapshot before/after the submission.
        std::vector<SessionSnapshot*> segment_snapshots;
        for (auto& snapshot : snapshots) {
            const bool belongs = snapshot.segment_id &&
                *snapshot.segment_id == matched.id;
            if (belongs) {
                segment_snapshots.push_back(&snapshot);
            }
        }
        std::sort(segment_snapshots.begin(), segment_snapshots.end(),
            [](const SessionSnapshot* lhs, const SessionSnapshot* rhs) {
                if (lhs->ts != rhs->ts) {
                    return lhs->ts < rhs->ts;
                }
                return lhs->id < rhs->id;
            });
        SessionSnapshot* nearest_before = nullptr;
        for (auto* snapshot : segment_snapshots) {
            if (snapshot->ts <= submission.creation_time_seconds) {
                if (nearest_before == nullptr || snapshot->ts >= nearest_before->ts) {
                    nearest_before = snapshot;
                }
            }
        }
        SessionSnapshot* nearest_after = nullptr;
        for (auto* snapshot : segment_snapshots) {
            if (snapshot->ts >= submission.creation_time_seconds) {
                if (nearest_after == nullptr || snapshot->ts <= nearest_after->ts) {
                    nearest_after = snapshot;
                    break;
                }
            }
        }
        SessionSnapshot* associated = nearest_before != nullptr ? nearest_before : nearest_after;
        if (associated != nullptr) {
            bool changed = false;
            if (associated->label.empty()) {
                associated->label = nearest_before != nullptr ? "before submit" : "after submit";
                changed = true;
            }
            if (!associated->submission_id) {
                associated->submission_id = submission.id;
                changed = true;
            }
            if (changed) {
                database.update_session_snapshot_metadata(*associated);
            }
        }

        SessionEvent event;
        event.session_id = session_id;
        event.segment_id = matched.id;
        if (associated != nullptr && associated->file_id) {
            event.file_id = associated->file_id;
            const auto path_it = file_paths.find(*associated->file_id);
            if (path_it != file_paths.end()) {
                event.file_path = path_it->second;
            }
        } else {
            for (const auto& file : files) {
                if (file.segment_id && *file.segment_id == matched.id) {
                    event.file_id = file.id;
                    event.file_path = file.path;
                    break;
                }
            }
        }
        event.ts = submission.creation_time_seconds;
        event.kind = SessionEventKind::Submission;
        event.submission_id = submission.id;
        if (associated != nullptr) {
            event.snapshot_id = associated->id;
        }
        event.meta = submission.verdict;
        database.insert_session_event(event);
        emitted_submission_events.insert(submission.id);
        existing_submission_ids.insert(submission.id);
    }

    for (const auto& [id, segment] : segment_updates) {
        (void)id;
        database.update_session_segment(segment);
    }

    return database.load_session_submissions(session_id).size();
}

} // namespace

std::size_t sync_session_submissions(
    const Config& cfg,
    const std::string& session_id,
    bool force_refresh
) {
    CacheDatabase database;
    const auto session_opt = database.load_session(session_id);
    if (!session_opt) {
        throw SessionError("Session not found: " + session_id);
    }
    const Session session = *session_opt;

    bool force_fetch = force_refresh;
    if (!force_fetch) {
        const auto state = database.get_sync_state("submissions", session.handle);
        const std::int64_t cutoff = session.ended_at.value_or(unix_now());
        if (!state || state->api_url != cfg.api_url || state->fetched_at < cutoff) {
            force_fetch = true;
        }
    }
    sync_user_submissions(cfg, session.handle, force_fetch, 30 * 60);
    const auto cached_submissions = database.load_submissions(session.handle);
    return link_session_submissions(database, cfg, session, cached_submissions);
}

SessionBulkSyncResult sync_all_sessions_from_cached_submissions(
    const Config& cfg,
    const std::string& handle
) {
    CacheDatabase database;
    SessionBulkSyncResult result;
    if (handle.empty()) {
        return result;
    }
    const auto cached_submissions = database.load_submissions(handle);
    const auto sessions = database.list_sessions(handle, 100000);
    for (const auto& session : sessions) {
        const auto before = database.load_session_submissions(session.id).size();
        const auto after = link_session_submissions(database, cfg, session, cached_submissions);
        if (after > before) {
            ++result.sessions_updated;
        }
        result.session_submissions += after;
    }
    return result;
}

void apply_session_retention(
    const Config& cfg,
    const std::string& session_id,
    RetentionMode mode
) {
    CacheDatabase database;
    const auto session = database.load_session(session_id);
    if (!session) {
        return;
    }
    if (mode == RetentionMode::Delete) {
        database.delete_session(session_id);
        return;
    }
    database.update_session_retention(session_id, mode);
    if (mode == RetentionMode::All) {
        return;
    }

    auto snapshots = database.load_session_snapshots(session_id, false);
    if (snapshots.empty()) {
        return;
    }
    std::set<int> keep_ids;
    if (mode == RetentionMode::Submissions) {
        const auto submissions = database.load_session_submissions(session_id);
        for (const auto& submission : submissions) {
            std::vector<const SessionSnapshot*> candidates;
            for (const auto& snapshot : snapshots) {
                if (!submission.segment_id || !snapshot.segment_id ||
                    *submission.segment_id == *snapshot.segment_id) {
                    candidates.push_back(&snapshot);
                }
            }
            if (candidates.empty()) {
                continue;
            }
            std::sort(candidates.begin(), candidates.end(),
                [](const SessionSnapshot* lhs, const SessionSnapshot* rhs) {
                    if (lhs->ts != rhs->ts) {
                        return lhs->ts < rhs->ts;
                    }
                    return lhs->id < rhs->id;
                });
            const SessionSnapshot* before = nullptr;
            for (const auto* snapshot : candidates) {
                if (snapshot->ts <= submission.creation_time_seconds) {
                    before = snapshot;
                }
            }
            if (before != nullptr) {
                keep_ids.insert(before->id);
            }
            for (const auto* snapshot : candidates) {
                if (snapshot->ts >= submission.creation_time_seconds) {
                    keep_ids.insert(snapshot->id);
                    break;
                }
            }
        }
    }
    // For `activity` keep_ids stays empty: all snapshot contents are cleared.
    for (const auto& snapshot : snapshots) {
        if (keep_ids.count(snapshot.id) == 0 && snapshot.has_content) {
            database.update_session_snapshot_content(snapshot.id, std::nullopt);
        }
    }
    (void)cfg;
}

Session stop_session(
    const Config& cfg,
    const std::string& handle,
    const std::string& session_id,
    std::optional<RetentionMode> retention,
    bool sync_before_stop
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

    const auto now = unix_now();
    if (session_is_stale(cfg, session, now)) {
        finalize_session_internal(cfg, database, session.id, SessionStatus::Interrupted);
    } else {
        if (session.status == SessionStatus::Active) {
            database.update_session_status(session.id, SessionStatus::Stopping);
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        bool finished = false;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto current = database.load_session(session.id);
            if (current &&
                (current->status == SessionStatus::Completed ||
                 current->status == SessionStatus::Interrupted)) {
                finished = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if (!finished) {
            spdlog::warn(
                "Watcher for session {} did not finalize in time; finalizing as interrupted",
                session.id
            );
            finalize_session_internal(cfg, database, session.id, SessionStatus::Interrupted);
        }
    }

    const Session stopped_session =
        database.load_session(session.id).value_or(session);
    post_process_session(cfg, session.id, retention, sync_before_stop);
    if (const auto final_session = database.load_session(session.id)) {
        return *final_session;
    }
    // Session was deleted by retention; return the stopped session snapshot.
    return stopped_session;
}

std::optional<Session> active_session(const std::string& handle) {
    CacheDatabase database;
    return database.find_active_session(handle);
}

std::optional<Session> get_session(const std::string& id) {
    CacheDatabase database;
    return database.load_session(id);
}

std::vector<Session> list_sessions(
    const Config& cfg,
    const std::string& handle,
    std::size_t limit
) {
    CacheDatabase database;
    auto sessions = database.list_sessions(handle, limit);
    const auto now = unix_now();
    for (auto& session : sessions) {
        if (session_is_stale(cfg, session, now)) {
            finalize_session_internal(cfg, database, session.id, SessionStatus::Interrupted);
            if (const auto updated = database.load_session(session.id)) {
                session = *updated;
            }
        }
    }
    return sessions;
}

std::optional<SessionDetails> describe_session(const Config& cfg, const std::string& id) {
    CacheDatabase database;
    auto session = database.load_session(id);
    if (!session) {
        return std::nullopt;
    }
    if (session_is_stale(cfg, *session, unix_now())) {
        finalize_session_internal(cfg, database, id, SessionStatus::Interrupted);
        session = database.load_session(id);
        if (!session) {
            return std::nullopt;
        }
    }

    SessionDetails details;
    details.session = *session;
    details.segments = database.load_session_segments(id);
    details.files = database.load_session_files(id);
    details.events = database.load_session_events(id);
    details.snapshots = database.load_session_snapshots(id, false);
    details.submissions = database.load_session_submissions(id);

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
    details.submission_stats = compute_submission_stats(details.session, details.submissions);
    details.timeline = build_session_timeline(
        summary_session,
        details.events,
        details.submissions,
        details.snapshots,
        0,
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
    const auto details = describe_session(cfg, active->id);
    if (!details) {
        return std::nullopt;
    }
    if (details->session.status != SessionStatus::Active &&
        details->session.status != SessionStatus::Stopping) {
        return std::nullopt;
    }
    return details;
}

std::vector<SessionSnapshot> session_snapshots(
    const std::string& session_id,
    bool include_content
) {
    CacheDatabase database;
    return database.load_session_snapshots(session_id, include_content);
}

std::optional<SessionSnapshot> session_snapshot(int snapshot_id, bool include_content) {
    CacheDatabase database;
    return database.load_session_snapshot(snapshot_id, include_content);
}

} // namespace cfrc
