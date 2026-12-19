// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/services/session_service.hpp"

#include "cfrc/domain/session.hpp"
#include "cfrc/domain/session_detect.hpp"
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
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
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

std::string normalize_extension(std::string ext) {
    const auto first = ext.find_first_not_of(" .\t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    ext = ext.substr(first);
    while (!ext.empty() && (ext.back() == ' ' || ext.back() == '\t' || ext.back() == '\r' ||
                            ext.back() == '\n' || ext.back() == '.')) {
        ext.pop_back();
    }
    for (char& ch : ext) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return ext;
}

std::vector<std::string> normalize_extensions(const std::vector<std::string>& raw) {
    std::vector<std::string> result;
    for (const auto& ext : raw) {
        auto normalized = normalize_extension(ext);
        if (!normalized.empty()) {
            result.push_back(std::move(normalized));
        }
    }
    return result;
}

bool is_ignored_directory_name(const std::string& name) {
    if (name.empty() || name.front() == '.') {
        return true;
    }
    static const std::unordered_set<std::string> kIgnored = {
        "build",
        "bin",
        "obj",
        "target",
        "node_modules",
        "cmake-build-debug",
        "cmake-build-release",
        "cmake-build-relwithdebinfo",
        "cache",
        "__pycache__",
    };
    return kIgnored.count(name) != 0;
}

bool file_matches_extensions(const std::filesystem::path& path,
                             const std::vector<std::string>& extensions) {
    if (extensions.empty()) {
        return true;
    }
    std::string ext = normalize_extension(path.extension().string());
    for (const auto& allowed : extensions) {
        if (ext == allowed) {
            return true;
        }
    }
    return false;
}

void discover_directory_files(
    const std::filesystem::path& root,
    bool recursive,
    const std::vector<std::string>& extensions,
    std::int64_t max_file_bytes,
    std::size_t max_files,
    std::vector<std::filesystem::path>& out
) {
    std::error_code ec;
    if (out.size() >= max_files) {
        return;
    }
    auto handle_entry = [&](const std::filesystem::directory_entry& entry) {
        if (out.size() >= max_files) {
            return;
        }
        std::error_code entry_ec;
        if (entry.is_directory(entry_ec)) {
            if (recursive && !entry_ec &&
                !is_ignored_directory_name(entry.path().filename().string())) {
                discover_directory_files(
                    entry.path(),
                    recursive,
                    extensions,
                    max_file_bytes,
                    max_files,
                    out
                );
            }
            return;
        }
        if (entry_ec || !entry.is_regular_file(entry_ec) || entry_ec) {
            return;
        }
        const std::string filename = entry.path().filename().string();
        if (!filename.empty() && filename.front() == '.') {
            return;
        }
        if (!file_matches_extensions(entry.path(), extensions)) {
            return;
        }
        try {
            (void)read_file_state(entry.path(), max_file_bytes);
        } catch (const FileWatcherError&) {
            return;
        }
        out.push_back(absolute_normalized(entry.path()));
    };

    if (recursive) {
        std::filesystem::recursive_directory_iterator it(
            root,
            std::filesystem::directory_options::skip_permission_denied,
            ec
        );
        while (!ec && it != std::filesystem::recursive_directory_iterator{}) {
            const auto& entry = *it;
            if (entry.is_directory(ec) && !ec &&
                is_ignored_directory_name(entry.path().filename().string())) {
                it.disable_recursion_pending();
                ++it;
                continue;
            }
            if (!ec) {
                handle_entry(entry);
            }
            it.increment(ec);
        }
        return;
    }

    for (const auto& entry : std::filesystem::directory_iterator(
             root,
             std::filesystem::directory_options::skip_permission_denied,
             ec)) {
        if (ec) {
            break;
        }
        if (entry.is_directory(ec) && !ec &&
            is_ignored_directory_name(entry.path().filename().string())) {
            continue;
        }
        handle_entry(entry);
    }
}

SessionSegment ensure_unassigned_segment(
    CacheDatabase& database,
    const std::string& session_id,
    std::int64_t started_at
) {
    const auto segments = database.load_session_segments(session_id);
    for (const auto& segment : segments) {
        if (segment.source == "freeform" && segment.label == "unassigned") {
            return segment;
        }
    }
    SessionSegment placeholder;
    placeholder.session_id = session_id;
    placeholder.label = "unassigned";
    placeholder.started_at = started_at;
    placeholder.source = "freeform";
    placeholder.confidence = "low";
    placeholder.confirmed = false;
    placeholder.status = "unknown";
    database.insert_session_segment(placeholder);
    return placeholder;
}

void discover_freestyle_into_session(
    CacheDatabase& database,
    const Config& cfg,
    const Session& session
) {
    if (session.mode != SessionMode::Freestyle || session.watch_root.empty()) {
        return;
    }
    std::error_code ec;
    const bool root_is_dir = std::filesystem::is_directory(session.watch_root, ec);
    FreestyleStartOptions options;
    options.path = session.watch_root;
    options.single_file = !root_is_dir;
    options.recursive = session.watch_recursive;
    options.extensions = session.watch_extensions;
    std::vector<std::filesystem::path> discovered;
    try {
        discovered = discover_freestyle_files(cfg, options);
    } catch (const std::exception& err) {
        spdlog::warn("Freestyle discovery failed: {}", err.what());
        return;
    }
    auto files = database.load_session_files(session.id);
    std::set<std::string> known_paths;
    for (const auto& file : files) {
        known_paths.insert(file.path);
    }
    if (files.size() >= static_cast<std::size_t>(cfg.session.max_tracked_files)) {
        return;
    }
    const std::int64_t now = unix_now();
    const auto segments = database.load_session_segments(session.id);
    if (segments.empty()) {
        return;
    }
    const auto placeholder = ensure_unassigned_segment(database, session.id, now);
    for (const auto& raw_path : discovered) {
        if (database.load_session_files(session.id).size() >=
            static_cast<std::size_t>(cfg.session.max_tracked_files)) {
            break;
        }
        const auto path = absolute_normalized(raw_path);
        const std::string path_string = path.string();
        if (known_paths.count(path_string) != 0) {
            continue;
        }
        FileState state;
        try {
            state = read_file_state(path, cfg.session.max_file_bytes);
        } catch (const FileWatcherError& err) {
            spdlog::warn("Skipping freestyle file {}: {}", path_string, err.what());
            continue;
        }
        known_paths.insert(path_string);
        SessionFile file;
        file.session_id = session.id;
        file.segment_id = placeholder.id;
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
        database.upsert_session_segment_file(placeholder.id, file.id, now);

        SessionEvent discovered_event;
        discovered_event.session_id = session.id;
        discovered_event.segment_id = placeholder.id;
        discovered_event.file_id = file.id;
        discovered_event.file_path = file.path;
        discovered_event.ts = now;
        discovered_event.kind = SessionEventKind::Note;
        discovered_event.bytes = file.start_bytes;
        discovered_event.lines = file.end_lines;
        discovered_event.meta = "file_discovered";
        database.insert_session_event(discovered_event);
        if (state.exists) {
            store_snapshot(
                database,
                cfg,
                session,
                placeholder,
                file,
                state,
                SnapshotTrigger::Start,
                "",
                now
            );
        }
    }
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
    if (session->mode == SessionMode::Freestyle) {
        try {
            (void)split_freestyle_session(cfg, session_id);
        } catch (const std::exception& err) {
            spdlog::warn("Freestyle detection failed: {}", err.what());
        }
    }
    if (sync_before_stop && cfg.session.auto_sync_on_stop) {
        try {
            sync_session_submissions(cfg, session_id, false);
        } catch (const std::exception& err) {
            spdlog::warn("Automatic session submission sync failed: {}", err.what());
        }
    }
    if (session->mode == SessionMode::Freestyle) {
        try {
            (void)split_freestyle_session(cfg, session_id);
        } catch (const std::exception& err) {
            spdlog::warn("Freestyle post-sync detection failed: {}", err.what());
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

std::vector<std::filesystem::path> discover_freestyle_files(
    const Config& cfg,
    const FreestyleStartOptions& options
) {
    if (options.path.empty()) {
        throw SessionError("Freestyle path must not be empty");
    }
    const auto path = absolute_normalized(options.path);
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (options.single_file) {
        if (std::filesystem::is_directory(path, ec)) {
            throw SessionError("Freestyle file path is a directory: " + path.string());
        }
        if (!exists) {
            const auto parent = path.parent_path();
            if (!parent.empty() && !std::filesystem::exists(parent, ec)) {
                throw SessionError("Parent directory does not exist: " + parent.string());
            }
        } else if (!std::filesystem::is_regular_file(path, ec)) {
            throw SessionError("Freestyle path is not a regular file: " + path.string());
        }
        return {path};
    }
    if (!exists) {
        throw SessionError("Directory does not exist: " + path.string());
    }
    if (!std::filesystem::is_directory(path, ec)) {
        throw SessionError("Freestyle directory path is not a directory: " + path.string());
    }
    const auto extensions = normalize_extensions(
        options.extensions.empty() ? cfg.session.freestyle_extensions : options.extensions
    );
    std::vector<std::filesystem::path> files;
    discover_directory_files(
        path,
        options.recursive,
        extensions,
        cfg.session.max_file_bytes,
        static_cast<std::size_t>(cfg.session.max_tracked_files),
        files
    );
    std::sort(files.begin(), files.end());
    files.erase(std::unique(files.begin(), files.end()), files.end());
    return files;
}

Session start_freestyle_session(
    const Config& cfg,
    const std::string& handle,
    const FreestyleStartOptions& options
) {
    if (handle.empty()) {
        throw SessionError("No Codeforces handle configured. Pass --handle or run `cfrc init`.");
    }
    if (options.path.empty()) {
        throw SessionError("Freestyle path must not be empty");
    }
    const auto root = absolute_normalized(options.path);
    std::error_code ec;
    if (!options.single_file) {
        if (!std::filesystem::exists(root, ec) ||
            !std::filesystem::is_directory(root, ec)) {
            throw SessionError("Directory does not exist: " + root.string());
        }
    } else if (std::filesystem::is_directory(root, ec)) {
        throw SessionError("Freestyle file path is a directory: " + root.string());
    }

    const auto discovered = discover_freestyle_files(cfg, options);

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
    session.mode = SessionMode::Freestyle;
    session.label = options.label;
    session.started_at = now;
    session.status = SessionStatus::Active;
    session.retention = cfg.session.default_retention;
    session.watcher_pid = current_process_id();
    session.heartbeat_at = now;
    session.watch_root = root.string();
    session.watch_recursive = options.recursive;
    session.watch_extensions = normalize_extensions(
        options.extensions.empty() ? cfg.session.freestyle_extensions : options.extensions
    );
    database.insert_session(session);

    SessionSegment placeholder = ensure_unassigned_segment(database, session.id, now);

    SessionEvent start_event;
    start_event.session_id = session.id;
    start_event.ts = now;
    start_event.kind = SessionEventKind::SessionStart;
    database.insert_session_event(start_event);

    for (const auto& raw_path : discovered) {
        const auto path = absolute_normalized(raw_path);
        FileState state;
        try {
            state = read_file_state(path, cfg.session.max_file_bytes);
        } catch (const FileWatcherError& err) {
            if (options.single_file) {
                database.delete_session(session.id);
                throw SessionError(err.what());
            }
            spdlog::warn("Skipping freestyle file {}: {}", path.string(), err.what());
            continue;
        }
        SessionFile file;
        file.session_id = session.id;
        file.segment_id = placeholder.id;
        file.path = path.string();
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
        database.upsert_session_segment_file(placeholder.id, file.id, now);

        SessionEvent discovered_event;
        discovered_event.session_id = session.id;
        discovered_event.segment_id = placeholder.id;
        discovered_event.file_id = file.id;
        discovered_event.file_path = file.path;
        discovered_event.ts = now;
        discovered_event.kind = SessionEventKind::Note;
        discovered_event.bytes = file.start_bytes;
        discovered_event.lines = file.end_lines;
        discovered_event.meta = "file_discovered";
        database.insert_session_event(discovered_event);

        if (state.exists) {
            store_snapshot(
                database,
                cfg,
                session,
                placeholder,
                file,
                state,
                SnapshotTrigger::Start,
                "",
                now
            );
        }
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

namespace {

int confidence_rank(const std::string& confidence) {
    if (confidence == "high") {
        return 3;
    }
    if (confidence == "medium") {
        return 2;
    }
    return 1;
}

std::string problem_segment_key(
    const std::optional<int>& contest_id,
    const std::string& problem_index,
    const std::string& label
) {
    if (contest_id && !problem_index.empty()) {
        return "p:" + std::to_string(*contest_id) + "/" + problem_index;
    }
    return "l:" + label;
}

void cleanup_empty_auto_segments(
    CacheDatabase& database,
    const std::string& session_id,
    const std::set<int>& keep_ids
) {
    std::map<int, int> references;
    for (const auto& event : database.load_session_events(session_id)) {
        if (event.segment_id) {
            ++references[*event.segment_id];
        }
    }
    for (const auto& snapshot : database.load_session_snapshots(session_id, false)) {
        if (snapshot.segment_id) {
            ++references[*snapshot.segment_id];
        }
    }
    for (const auto& file : database.load_session_files(session_id)) {
        if (file.segment_id) {
            ++references[*file.segment_id];
        }
    }
    for (const auto& submission : database.load_session_submissions(session_id)) {
        if (submission.segment_id) {
            ++references[*submission.segment_id];
        }
    }
    for (const auto& segment : database.load_session_segments(session_id)) {
        if (keep_ids.count(segment.id) != 0 || segment.confirmed ||
            segment.source == "manual") {
            continue;
        }
        if (references[segment.id] == 0) {
            database.delete_session_segment(segment.id);
        }
    }
}

void refresh_segment_bounds(
    CacheDatabase& database,
    const std::string& session_id,
    SessionSegment& segment
) {
    const auto events = database.load_session_events(session_id);
    const auto snapshots = database.load_session_snapshots(session_id, false);
    const auto files = database.load_session_files(session_id);
    const auto submissions = database.load_session_submissions(session_id);
    std::int64_t started = segment.started_at > 0 ? segment.started_at : std::numeric_limits<std::int64_t>::max();
    std::optional<std::int64_t> ended = segment.ended_at;
    bool has_status_ok = false;
    bool has_status_any = false;
    for (const auto& event : events) {
        if (event.segment_id && *event.segment_id == segment.id) {
            started = std::min(started, event.ts);
            ended = std::max(ended.value_or(event.ts), event.ts);
        }
    }
    for (const auto& snapshot : snapshots) {
        if (snapshot.segment_id && *snapshot.segment_id == segment.id) {
            started = std::min(started, snapshot.ts);
            ended = std::max(ended.value_or(snapshot.ts), snapshot.ts);
        }
    }
    for (const auto& file : files) {
        if (file.segment_id && *file.segment_id == segment.id) {
            started = std::min(started, file.first_seen);
            ended = std::max(ended.value_or(file.last_seen), file.last_seen);
        }
    }
    for (const auto& submission : submissions) {
        if (submission.segment_id && *submission.segment_id == segment.id) {
            has_status_any = true;
            if (submission.solved()) {
                has_status_ok = true;
            }
            ended = std::max(ended.value_or(submission.creation_time_seconds),
                             submission.creation_time_seconds);
        }
    }
    if (started == std::numeric_limits<std::int64_t>::max()) {
        started = segment.started_at;
    }
    segment.started_at = started;
    segment.ended_at = ended;
    if (has_status_ok) {
        segment.status = "solved";
    } else if (has_status_any) {
        segment.status = "unsolved";
    }
    database.update_session_segment(segment);
}

} // namespace

SessionSplitResult split_freestyle_session(
    const Config& cfg,
    const std::string& session_id
) {
    CacheDatabase database;
    const auto session_opt = database.load_session(session_id);
    if (!session_opt) {
        throw SessionError("Session not found: " + session_id);
    }
    Session session = *session_opt;
    if (session.mode != SessionMode::Freestyle) {
        throw SessionError("`session split` is only available for freestyle sessions");
    }

    auto segments = database.load_session_segments(session_id);
    auto files = database.load_session_files(session_id);
    const auto events = database.load_session_events(session_id);
    auto snapshots = database.load_session_snapshots(session_id, true);

    auto is_placeholder = [](const SessionSegment& segment) {
        return segment.source == "freeform" && segment.label == "unassigned";
    };
    auto is_processable = [&](const SessionSegment& segment) {
        if (segment.source == "manual" || segment.confirmed) {
            return false;
        }
        return true;
    };

    std::map<int, SessionSegment> segments_by_id;
    for (const auto& segment : segments) {
        segments_by_id.emplace(segment.id, segment);
    }

    std::set<int> old_processable_ids;
    std::vector<SessionFile> process_files;
    for (const auto& file : files) {
        if (file.segment_id) {
            const auto it = segments_by_id.find(*file.segment_id);
            if (it != segments_by_id.end()) {
                if (!is_processable(it->second)) {
                    continue;
                }
                old_processable_ids.insert(it->second.id);
            }
        }
        process_files.push_back(file);
    }

    const auto& cached_submissions = database.load_submissions(session.handle);
    const std::int64_t grace = cfg.session.sync_grace_seconds;
    const std::int64_t window_start = session.started_at - grace;
    const std::int64_t window_end = session.ended_at.value_or(unix_now()) + grace;
    std::vector<Submission> window_submissions;
    for (const auto& submission : cached_submissions) {
        if (submission.creation_time_seconds >= window_start &&
            submission.creation_time_seconds <= window_end) {
            window_submissions.push_back(submission);
        }
    }
    std::sort(window_submissions.begin(), window_submissions.end(),
        [](const Submission& lhs, const Submission& rhs) {
            if (lhs.creation_time_seconds != rhs.creation_time_seconds) {
                return lhs.creation_time_seconds < rhs.creation_time_seconds;
            }
            return lhs.id < rhs.id;
        });

    std::map<int, std::vector<std::int64_t>> activity_by_file;
    for (const auto& event : events) {
        if (event.file_id &&
            (event.kind == SessionEventKind::Change || event.kind == SessionEventKind::Save)) {
            activity_by_file[*event.file_id].push_back(event.ts);
        }
    }
    for (auto& [file_id, ts_list] : activity_by_file) {
        (void)file_id;
        std::sort(ts_list.begin(), ts_list.end());
    }

    struct DetectionState {
        std::optional<ProblemDetection> detection;
        std::vector<std::pair<std::int64_t, ProblemRef>> submissions;
        bool scratchpad = false;
    };
    std::map<int, DetectionState> states;

    auto latest_snapshot_content = [&](int file_id) -> std::optional<std::string> {
        std::optional<std::string> content;
        for (const auto& snapshot : snapshots) {
            if (snapshot.file_id && *snapshot.file_id == file_id && snapshot.content) {
                content = snapshot.content;
            }
        }
        return content;
    };

    for (const auto& file : process_files) {
        std::optional<std::string> content;
        try {
            const FileState current = read_file_state(file.path, cfg.session.max_file_bytes);
            if (current.exists) {
                content = current.content;
            }
        } catch (const FileWatcherError&) {
            // Fall through to latest snapshot content.
        }
        if (!content) {
            content = latest_snapshot_content(file.id);
        }
        std::optional<ProblemDetection> detection;
        if (content) {
            detection = detect_problem_from_header(*content);
        }
        if (!detection) {
            detection = detect_problem_from_path(file.path);
        }
        if (detection) {
            for (const auto& submission : window_submissions) {
                if (submission.contest_id == detection->problem.contest_id &&
                    submission.problem_index == detection->problem.index) {
                    detection->confidence = "high";
                    detection->reason += " + matching submission";
                    break;
                }
            }
        }
        states[file.id].detection = std::move(detection);
    }

    std::vector<SessionFile> unresolved;
    for (const auto& file : process_files) {
        if (!states[file.id].detection) {
            unresolved.push_back(file);
        }
    }
    if (!unresolved.empty() && !window_submissions.empty()) {
        if (unresolved.size() == 1) {
            auto& state = states[unresolved.front().id];
            for (const auto& submission : window_submissions) {
                state.submissions.emplace_back(
                    submission.creation_time_seconds,
                    ProblemRef{submission.contest_id, submission.problem_index}
                );
            }
        } else {
            for (const auto& submission : window_submissions) {
                int best_file_id = -1;
                std::int64_t best_ts = std::numeric_limits<std::int64_t>::min();
                int ties = 0;
                for (const auto& file : unresolved) {
                    const auto it = activity_by_file.find(file.id);
                    if (it == activity_by_file.end()) {
                        continue;
                    }
                    std::int64_t latest_before = std::numeric_limits<std::int64_t>::min();
                    for (std::int64_t ts : it->second) {
                        if (ts <= submission.creation_time_seconds && ts > latest_before) {
                            latest_before = ts;
                        }
                    }
                    if (latest_before == std::numeric_limits<std::int64_t>::min()) {
                        continue;
                    }
                    if (submission.creation_time_seconds - latest_before > 4 * 3600) {
                        continue;
                    }
                    if (latest_before > best_ts) {
                        best_ts = latest_before;
                        best_file_id = file.id;
                        ties = 1;
                    } else if (latest_before == best_ts) {
                        ++ties;
                    }
                }
                if (best_file_id >= 0 && ties == 1) {
                    states[best_file_id].submissions.emplace_back(
                        submission.creation_time_seconds,
                        ProblemRef{submission.contest_id, submission.problem_index}
                    );
                }
            }
        }
    }
    for (const auto& file : unresolved) {
        auto& state = states[file.id];
        if (state.detection || state.submissions.empty()) {
            continue;
        }
        std::sort(state.submissions.begin(), state.submissions.end(),
            [](const auto& lhs, const auto& rhs) {
                return lhs.first < rhs.first;
            });
        std::set<std::string> distinct;
        for (const auto& [ts, problem] : state.submissions) {
            (void)ts;
            distinct.insert(problem.key());
        }
        if (distinct.size() == 1) {
            ProblemDetection detection;
            detection.problem = state.submissions.front().second;
            detection.source = "submission";
            detection.confidence = "medium";
            detection.reason = "Submission correlation";
            state.detection = std::move(detection);
        } else {
            state.scratchpad = true;
        }
    }

    const auto problem_catalog = database.load_problems();
    auto lookup_problem = [&](const ProblemRef& ref) -> const Problem* {
        for (const auto& problem : problem_catalog) {
            if (problem.contest_id == ref.contest_id && problem.index == ref.index) {
                return &problem;
            }
        }
        return nullptr;
    };

    auto find_matching_segment = [&](const std::optional<int>& contest_id,
                                     const std::string& problem_index,
                                     const std::string& label) -> std::optional<std::size_t> {
        for (std::size_t i = 0; i < segments.size(); ++i) {
            const auto& segment = segments[i];
            if (is_placeholder(segment)) {
                continue;
            }
            if (contest_id && !problem_index.empty()) {
                if (segment.contest_id && !segment.problem_index.empty() &&
                    *segment.contest_id == *contest_id &&
                    segment.problem_index == problem_index) {
                    return i;
                }
            } else if (!label.empty() && segment.problem_index.empty() &&
                       segment.label == label) {
                return i;
            }
        }
        return std::nullopt;
    };

    const bool auto_confirm_high = cfg.session.freestyle_auto_confirm == "high";
    auto get_or_create_segment = [&](const std::optional<int>& contest_id,
                                     const std::string& problem_index,
                                     const std::string& label,
                                     const std::string& source,
                                     const std::string& confidence,
                                     bool confirmed,
                                     std::int64_t started_hint) -> SessionSegment {
        const auto existing = find_matching_segment(contest_id, problem_index, label);
        if (existing) {
            auto& segment = segments[*existing];
            bool changed = false;
            if (segment.source != "manual") {
                const int new_rank = confidence_rank(confidence);
                const int old_rank = confidence_rank(segment.confidence);
                if (new_rank > old_rank || (confirmed && !segment.confirmed) ||
                    (segment.source == "freeform" && source != "freeform")) {
                    segment.source = source;
                    segment.confidence = confidence;
                    segment.confirmed = segment.confirmed || confirmed;
                    changed = true;
                }
            }
            if (started_hint > 0 && started_hint < segment.started_at) {
                segment.started_at = started_hint;
                changed = true;
            }
            if (changed) {
                database.update_session_segment(segment);
            }
            return segment;
        }
        SessionSegment segment;
        segment.session_id = session_id;
        segment.contest_id = contest_id;
        if (contest_id && !problem_index.empty()) {
            segment.problem_index = problem_index;
            const ProblemRef ref{*contest_id, problem_index};
            if (const auto* problem = lookup_problem(ref)) {
                segment.problem_name = problem->name;
                segment.problem_rating = problem->rating;
                segment.problem_tags = problem->tags;
            }
        }
        segment.label = label;
        segment.started_at = started_hint > 0 ? started_hint : session.started_at;
        segment.source = source;
        segment.confidence = confidence;
        segment.confirmed = confirmed;
        segment.status = "unknown";
        database.insert_session_segment(segment);
        segments.push_back(segment);
        segments_by_id[segment.id] = segment;
        return segment;
    };

    auto ensure_local_placeholder = [&]() -> SessionSegment {
        for (const auto& segment : segments) {
            if (is_placeholder(segment)) {
                return segment;
            }
        }
        SessionSegment placeholder;
        placeholder.session_id = session_id;
        placeholder.label = "unassigned";
        placeholder.started_at = session.started_at;
        placeholder.source = "freeform";
        placeholder.confidence = "low";
        placeholder.confirmed = false;
        placeholder.status = "unknown";
        database.insert_session_segment(placeholder);
        segments.push_back(placeholder);
        segments_by_id[placeholder.id] = placeholder;
        return placeholder;
    };

    auto move_file_activity = [&](SessionFile& file, int target_segment_id) {
        database.reassign_session_file_range(
            session_id,
            file.id,
            std::numeric_limits<std::int64_t>::min(),
            std::numeric_limits<std::int64_t>::max(),
            target_segment_id
        );
        file.segment_id = target_segment_id;
        database.update_session_file(file);
        database.upsert_session_segment_file(
            target_segment_id,
            file.id,
            file.first_seen
        );
    };

    std::set<int> touched_segments;
    std::optional<int> placeholder_id;
    for (auto& file : process_files) {
        auto& state = states[file.id];
        if (state.detection) {
            const auto& detection = *state.detection;
            const ProblemRef ref = detection.problem;
            const bool confirmed = detection.confidence == "high" && auto_confirm_high;
            const auto target = get_or_create_segment(
                ref.contest_id,
                ref.index,
                "",
                detection.source,
                detection.confidence,
                confirmed,
                file.first_seen
            );
            move_file_activity(file, target.id);
            touched_segments.insert(target.id);
        } else if (state.scratchpad && !state.submissions.empty()) {
            std::map<std::string, SessionSegment> target_by_key;
            for (const auto& [ts, problem] : state.submissions) {
                (void)ts;
                const std::string key = problem.key();
                if (target_by_key.count(key) != 0) {
                    continue;
                }
                target_by_key.emplace(
                    key,
                    get_or_create_segment(
                        problem.contest_id,
                        problem.index,
                        "",
                        "inferred",
                        "low",
                        false,
                        file.first_seen
                    )
                );
            }
            int last_target_id = target_by_key.begin()->second.id;
            for (const auto& event : events) {
                if (!event.file_id || *event.file_id != file.id) {
                    continue;
                }
                const auto problem = problem_for_scratchpad_event(
                    event.ts,
                    state.submissions
                );
                if (!problem) {
                    continue;
                }
                const auto it = target_by_key.find(problem->key());
                if (it == target_by_key.end()) {
                    continue;
                }
                database.update_session_event_segment(event.id, it->second.id);
                last_target_id = it->second.id;
            }
            for (const auto& snapshot : snapshots) {
                if (!snapshot.file_id || *snapshot.file_id != file.id) {
                    continue;
                }
                const auto problem = problem_for_scratchpad_event(
                    snapshot.ts,
                    state.submissions
                );
                if (!problem) {
                    continue;
                }
                const auto it = target_by_key.find(problem->key());
                if (it == target_by_key.end()) {
                    continue;
                }
                database.update_session_snapshot_segment(snapshot.id, it->second.id);
                last_target_id = it->second.id;
            }
            file.segment_id = last_target_id;
            database.update_session_file(file);
            for (const auto& [key, target] : target_by_key) {
                (void)key;
                database.upsert_session_segment_file(target.id, file.id, file.first_seen);
                touched_segments.insert(target.id);
            }
        } else {
            const auto placeholder = ensure_local_placeholder();
            placeholder_id = placeholder.id;
            move_file_activity(file, placeholder.id);
            touched_segments.insert(placeholder.id);
        }
    }

    if (!old_processable_ids.empty()) {
        std::set<int> keep = touched_segments;
        if (placeholder_id) {
            keep.insert(*placeholder_id);
        }
        keep.insert(old_processable_ids.begin(), old_processable_ids.end());
        // Delete empty old auto segments but keep touched/new ones and manual/confirmed.
        cleanup_empty_auto_segments(database, session_id, keep);
        // Cleanup passes keep old ids, so explicitly remove old empty IDs that are not touched.
        // Re-run with only touched + confirmed/manual handled by helper.
        cleanup_empty_auto_segments(database, session_id, touched_segments);
    }

    for (const auto& segment : database.load_session_segments(session_id)) {
        if (touched_segments.count(segment.id) != 0) {
            SessionSegment working = segment;
            refresh_segment_bounds(database, session_id, working);
        }
    }

    SessionSplitResult result;
    auto details = describe_session(cfg, session_id);
    if (details) {
        result.details = std::move(*details);
    }
    for (const auto& segment : result.details.segments) {
        if (!segment.confirmed) {
            ++result.proposed_segments;
        }
    }
    return result;
}

SessionSegment assign_session_file(
    const Config& cfg,
    const std::string& session_id,
    const std::filesystem::path& file_path,
    std::optional<int> contest_id,
    const std::string& problem_index,
    const std::string& label,
    std::optional<std::int64_t> from_ts,
    std::optional<std::int64_t> to_ts
) {
    (void)cfg;
    CacheDatabase database;
    const auto session_opt = database.load_session(session_id);
    if (!session_opt) {
        throw SessionError("Session not found: " + session_id);
    }
    const Session session = *session_opt;
    if (file_path.empty()) {
        throw SessionError("Pass --file to assign a file");
    }
    const std::string wanted_path = absolute_normalized(file_path).string();
    auto files = database.load_session_files(session_id);
    SessionFile* file = nullptr;
    for (auto& candidate : files) {
        if (candidate.path == wanted_path) {
            file = &candidate;
            break;
        }
    }
    if (file == nullptr) {
        throw SessionError("File is not tracked by this session: " + wanted_path);
    }
    if ((!contest_id || problem_index.empty()) && label.empty()) {
        throw SessionError("Pass a problem or label for the assignment target");
    }

    auto segments = database.load_session_segments(session_id);
    auto match_segment = [&]() -> std::optional<std::size_t> {
        for (std::size_t i = 0; i < segments.size(); ++i) {
            const auto& segment = segments[i];
            if (segment.source == "freeform" && segment.label == "unassigned") {
                continue;
            }
            if (contest_id && !problem_index.empty()) {
                if (segment.contest_id && !segment.problem_index.empty() &&
                    *segment.contest_id == *contest_id &&
                    segment.problem_index == problem_index) {
                    return i;
                }
            } else if (!label.empty() && segment.problem_index.empty() &&
                       segment.label == label) {
                return i;
            }
        }
        return std::nullopt;
    };

    SessionSegment target;
    const auto existing = match_segment();
    if (existing) {
        target = segments[*existing];
        target.confirmed = true;
        target.source = "manual";
        target.confidence = "high";
        target.started_at = std::min(
            target.started_at > 0 ? target.started_at : session.started_at,
            from_ts.value_or(file->first_seen)
        );
        database.update_session_segment(target);
    } else {
        target.session_id = session_id;
        target.contest_id = contest_id;
        if (contest_id && !problem_index.empty()) {
            target.problem_index = problem_index;
            for (const auto& problem : database.load_problems()) {
                if (problem.contest_id == *contest_id && problem.index == problem_index) {
                    target.problem_name = problem.name;
                    target.problem_rating = problem.rating;
                    target.problem_tags = problem.tags;
                    break;
                }
            }
        }
        target.label = label;
        target.started_at = from_ts.value_or(file->first_seen);
        target.source = "manual";
        target.confidence = "high";
        target.confirmed = true;
        target.status = "unknown";
        database.insert_session_segment(target);
        segments.push_back(target);
    }

    const std::int64_t range_from = from_ts.value_or(
        std::numeric_limits<std::int64_t>::min()
    );
    const std::int64_t range_to = to_ts.value_or(
        std::numeric_limits<std::int64_t>::max()
    );
    const bool full_range = !from_ts.has_value() && !to_ts.has_value();
    database.reassign_session_file_range(
        session_id,
        file->id,
        range_from,
        range_to,
        target.id
    );
    if (full_range) {
        file->segment_id = target.id;
    } else {
        const auto events = database.load_session_events(session_id);
        const auto snapshots = database.load_session_snapshots(session_id, false);
        std::int64_t max_ts = std::numeric_limits<std::int64_t>::min();
        for (const auto& event : events) {
            if (event.file_id && *event.file_id == file->id) {
                max_ts = std::max(max_ts, event.ts);
            }
        }
        for (const auto& snapshot : snapshots) {
            if (snapshot.file_id && *snapshot.file_id == file->id) {
                max_ts = std::max(max_ts, snapshot.ts);
            }
        }
        if (max_ts >= range_from && max_ts <= range_to) {
            file->segment_id = target.id;
        }
    }
    database.update_session_file(*file);
    database.upsert_session_segment_file(
        target.id,
        file->id,
        from_ts.value_or(file->first_seen),
        to_ts
    );
    refresh_segment_bounds(database, session_id, target);
    cleanup_empty_auto_segments(database, session_id, {target.id});
    return target;
}

void unassign_session_file(
    const Config& cfg,
    const std::string& session_id,
    const std::optional<std::filesystem::path>& file_path,
    std::optional<int> segment_id
) {
    (void)cfg;
    CacheDatabase database;
    const auto session_opt = database.load_session(session_id);
    if (!session_opt) {
        throw SessionError("Session not found: " + session_id);
    }
    const Session session = *session_opt;
    auto segments = database.load_session_segments(session_id);
    SessionSegment placeholder;
    bool found_placeholder = false;
    for (const auto& segment : segments) {
        if (segment.source == "freeform" && segment.label == "unassigned") {
            placeholder = segment;
            found_placeholder = true;
            break;
        }
    }
    if (!found_placeholder) {
        placeholder.session_id = session_id;
        placeholder.label = "unassigned";
        placeholder.started_at = session.started_at;
        placeholder.source = "freeform";
        placeholder.confidence = "low";
        placeholder.confirmed = false;
        placeholder.status = "unknown";
        database.insert_session_segment(placeholder);
    }
    if (file_path && !file_path->empty()) {
        const std::string wanted = absolute_normalized(*file_path).string();
        auto files = database.load_session_files(session_id);
        SessionFile* file = nullptr;
        for (auto& candidate : files) {
            if (candidate.path == wanted) {
                file = &candidate;
                break;
            }
        }
        if (file == nullptr) {
            throw SessionError("File is not tracked by this session: " + wanted);
        }
        database.reassign_session_file_range(
            session_id,
            file->id,
            std::numeric_limits<std::int64_t>::min(),
            std::numeric_limits<std::int64_t>::max(),
            placeholder.id
        );
        file->segment_id = placeholder.id;
        database.update_session_file(*file);
        database.upsert_session_segment_file(placeholder.id, file->id, file->first_seen);
    } else if (segment_id) {
        if (*segment_id == placeholder.id) {
            return;
        }
        const auto segments_now = database.load_session_segments(session_id);
        const auto it = std::find_if(segments_now.begin(), segments_now.end(),
            [&](const SessionSegment& segment) { return segment.id == *segment_id; });
        if (it == segments_now.end()) {
            throw SessionError("Segment not found: " + std::to_string(*segment_id));
        }
        database.update_session_segment_references(session_id, *segment_id, placeholder.id);
        database.delete_session_segment(*segment_id);
    } else {
        throw SessionError("Pass --file or --segment to unassign");
    }
    refresh_segment_bounds(database, session_id, placeholder);
    cleanup_empty_auto_segments(database, session_id, {placeholder.id});
}

SessionSegment merge_session_segments(
    const Config& cfg,
    const std::string& session_id,
    const std::vector<int>& segment_ids
) {
    (void)cfg;
    if (segment_ids.size() < 2) {
        throw SessionError("Pass at least two segment IDs to merge");
    }
    CacheDatabase database;
    const auto session_opt = database.load_session(session_id);
    if (!session_opt) {
        throw SessionError("Session not found: " + session_id);
    }
    auto segments = database.load_session_segments(session_id);
    std::unordered_set<int> unique_ids;
    std::vector<SessionSegment> selected;
    for (int id : segment_ids) {
        if (!unique_ids.insert(id).second) {
            continue;
        }
        const auto it = std::find_if(segments.begin(), segments.end(),
            [&](const SessionSegment& segment) { return segment.id == id; });
        if (it == segments.end()) {
            throw SessionError("Segment not found: " + std::to_string(id));
        }
        selected.push_back(*it);
    }
    if (selected.size() < 2) {
        throw SessionError("Pass at least two distinct segment IDs to merge");
    }
    SessionSegment target = selected.front();
    for (std::size_t i = 1; i < selected.size(); ++i) {
        const auto& source = selected[i];
        database.update_session_segment_references(session_id, source.id, target.id);
        database.delete_session_segment(source.id);
        target.started_at = std::min(target.started_at, source.started_at);
        if (source.ended_at) {
            target.ended_at = std::max(
                target.ended_at.value_or(*source.ended_at),
                *source.ended_at
            );
        }
        if (source.status == "solved") {
            target.status = "solved";
        }
        if (target.label.empty() && !source.label.empty() && target.problem_index.empty()) {
            target.label = source.label;
        }
    }
    target.source = "manual";
    target.confidence = "high";
    target.confirmed = true;
    database.update_session_segment(target);
    for (const auto& file : database.load_session_files(session_id)) {
        if (file.segment_id && *file.segment_id == target.id) {
            database.upsert_session_segment_file(target.id, file.id, file.first_seen);
        }
    }
    return target;
}

SessionSegment confirm_session_segment(
    const Config& cfg,
    const std::string& session_id,
    int segment_id
) {
    (void)cfg;
    CacheDatabase database;
    if (!database.load_session(session_id)) {
        throw SessionError("Session not found: " + session_id);
    }
    auto segments = database.load_session_segments(session_id);
    for (auto& segment : segments) {
        if (segment.id == segment_id) {
            segment.confirmed = true;
            database.update_session_segment(segment);
            return segment;
        }
    }
    throw SessionError("Segment not found: " + std::to_string(segment_id));
}

void set_session_note(const std::string& session_id, const std::string& note) {
    CacheDatabase database;
    if (!database.load_session(session_id)) {
        throw SessionError("Session not found: " + session_id);
    }
    database.update_session_note(session_id, note);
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
    if (initial_segments.empty() ||
        (initial_files.empty() && session.watch_root.empty())) {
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

    auto poll_all = [&]() -> bool {
        bool changed_any = false;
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
                changed_any = true;
            } catch (const FileWatcherError& err) {
                spdlog::warn("Session watcher: {}", err.what());
            }
        }
        return changed_any;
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
    auto last_activity = std::chrono::steady_clock::now();
    auto last_discovery = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    auto last_auto_sync = std::chrono::steady_clock::now();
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

        const auto steady_now = std::chrono::steady_clock::now();
        if (session.mode == SessionMode::Freestyle &&
            steady_now - last_discovery >= std::chrono::milliseconds(250)) {
            try {
                discover_freestyle_into_session(database, cfg, session);
            } catch (const std::exception& err) {
                spdlog::warn("Freestyle discovery error: {}", err.what());
            }
            last_discovery = steady_now;
        }
        const bool changed = poll_all();
        if (changed) {
            last_activity = steady_now;
        }
        interval_snapshots();

        if (cfg.session.idle_auto_stop_minutes > 0 &&
            steady_now - last_activity >=
                std::chrono::minutes(cfg.session.idle_auto_stop_minutes)) {
            spdlog::info(
                "Auto-stopping idle session {} after {} minute(s) without activity",
                session_id,
                cfg.session.idle_auto_stop_minutes
            );
            stopped_by_signal = true;
            break;
        }
        if (cfg.session.auto_sync_interval_seconds > 0 &&
            steady_now - last_auto_sync >=
                std::chrono::seconds(cfg.session.auto_sync_interval_seconds)) {
            try {
                (void)sync_session_submissions(cfg, session_id, false);
                if (session.mode == SessionMode::Freestyle) {
                    (void)split_freestyle_session(cfg, session_id);
                }
            } catch (const std::exception& err) {
                spdlog::debug("Periodic session sync skipped: {}", err.what());
            }
            last_auto_sync = steady_now;
            database.update_session_watcher(session_id, current_process_id(), unix_now());
            last_heartbeat = steady_now;
        }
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
