// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/domain/session.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>
#include <unordered_map>

namespace cfrc {

namespace {

std::string lower_ascii(std::string value) {
    for (char& ch : value) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return value;
}

std::vector<std::string> split_lines(const std::string& content) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < content.size()) {
        const auto pos = content.find('\n', start);
        if (pos == std::string::npos) {
            std::string line = content.substr(start);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            lines.push_back(std::move(line));
            break;
        }
        std::string line = content.substr(start, pos - start);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(std::move(line));
        start = pos + 1;
    }
    return lines;
}

constexpr std::size_t kMaxPatchBytes = 65536;
constexpr std::size_t kMaxLcsCells = 4'000'000;

void append_patch_line(std::string& patch, char prefix, const std::string& line) {
    if (patch.size() >= kMaxPatchBytes) {
        return;
    }
    const std::size_t needed = 1 + line.size() + 1;
    if (patch.size() + needed > kMaxPatchBytes) {
        if (patch.size() + 24 <= kMaxPatchBytes) {
            patch += "\n... (patch truncated)";
        }
        return;
    }
    patch += prefix;
    patch += line;
    patch += '\n';
}

} // namespace

std::string session_mode_to_string(SessionMode mode) {
    switch (mode) {
    case SessionMode::Problem:
        return "problem";
    case SessionMode::Multi:
        return "multi";
    case SessionMode::Freestyle:
        return "freestyle";
    }
    return "problem";
}

std::optional<SessionMode> parse_session_mode(std::string_view value) {
    const std::string normalized = lower_ascii(std::string(value));
    if (normalized == "problem") {
        return SessionMode::Problem;
    }
    if (normalized == "multi") {
        return SessionMode::Multi;
    }
    if (normalized == "freestyle") {
        return SessionMode::Freestyle;
    }
    return std::nullopt;
}

std::string session_status_to_string(SessionStatus status) {
    switch (status) {
    case SessionStatus::Active:
        return "active";
    case SessionStatus::Stopping:
        return "stopping";
    case SessionStatus::Completed:
        return "completed";
    case SessionStatus::Interrupted:
        return "interrupted";
    }
    return "active";
}

std::optional<SessionStatus> parse_session_status(std::string_view value) {
    const std::string normalized = lower_ascii(std::string(value));
    if (normalized == "active") {
        return SessionStatus::Active;
    }
    if (normalized == "stopping") {
        return SessionStatus::Stopping;
    }
    if (normalized == "completed") {
        return SessionStatus::Completed;
    }
    if (normalized == "interrupted") {
        return SessionStatus::Interrupted;
    }
    return std::nullopt;
}

std::string retention_mode_to_string(RetentionMode mode) {
    switch (mode) {
    case RetentionMode::All:
        return "all";
    case RetentionMode::Submissions:
        return "submissions";
    case RetentionMode::Activity:
        return "activity";
    case RetentionMode::Delete:
        return "delete";
    }
    return "all";
}

std::optional<RetentionMode> parse_retention_mode(std::string_view value) {
    const std::string normalized = lower_ascii(std::string(value));
    if (normalized == "all") {
        return RetentionMode::All;
    }
    if (normalized == "submissions") {
        return RetentionMode::Submissions;
    }
    if (normalized == "activity") {
        return RetentionMode::Activity;
    }
    if (normalized == "delete") {
        return RetentionMode::Delete;
    }
    return std::nullopt;
}

std::string snapshot_trigger_to_string(SnapshotTrigger trigger) {
    switch (trigger) {
    case SnapshotTrigger::Start:
        return "start";
    case SnapshotTrigger::Manual:
        return "manual";
    case SnapshotTrigger::Save:
        return "save";
    case SnapshotTrigger::Interval:
        return "interval";
    case SnapshotTrigger::Submission:
        return "submission";
    case SnapshotTrigger::End:
        return "end";
    }
    return "start";
}

std::optional<SnapshotTrigger> parse_snapshot_trigger(std::string_view value) {
    const std::string normalized = lower_ascii(std::string(value));
    if (normalized == "start") {
        return SnapshotTrigger::Start;
    }
    if (normalized == "manual") {
        return SnapshotTrigger::Manual;
    }
    if (normalized == "save") {
        return SnapshotTrigger::Save;
    }
    if (normalized == "interval") {
        return SnapshotTrigger::Interval;
    }
    if (normalized == "submission") {
        return SnapshotTrigger::Submission;
    }
    if (normalized == "end") {
        return SnapshotTrigger::End;
    }
    return std::nullopt;
}

std::string session_event_kind_to_string(SessionEventKind kind) {
    switch (kind) {
    case SessionEventKind::SessionStart:
        return "session_start";
    case SessionEventKind::SessionEnd:
        return "session_end";
    case SessionEventKind::Change:
        return "change";
    case SessionEventKind::Save:
        return "save";
    case SessionEventKind::IdleStart:
        return "idle_start";
    case SessionEventKind::IdleEnd:
        return "idle_end";
    case SessionEventKind::Snapshot:
        return "snapshot";
    case SessionEventKind::Note:
        return "note";
    case SessionEventKind::Submission:
        return "submission";
    case SessionEventKind::Verdict:
        return "verdict";
    }
    return "change";
}

std::optional<SessionEventKind> parse_session_event_kind(std::string_view value) {
    const std::string normalized = lower_ascii(std::string(value));
    if (normalized == "session_start") {
        return SessionEventKind::SessionStart;
    }
    if (normalized == "session_end") {
        return SessionEventKind::SessionEnd;
    }
    if (normalized == "change") {
        return SessionEventKind::Change;
    }
    if (normalized == "save") {
        return SessionEventKind::Save;
    }
    if (normalized == "idle_start") {
        return SessionEventKind::IdleStart;
    }
    if (normalized == "idle_end") {
        return SessionEventKind::IdleEnd;
    }
    if (normalized == "snapshot") {
        return SessionEventKind::Snapshot;
    }
    if (normalized == "note") {
        return SessionEventKind::Note;
    }
    if (normalized == "submission") {
        return SessionEventKind::Submission;
    }
    if (normalized == "verdict") {
        return SessionEventKind::Verdict;
    }
    return std::nullopt;
}

std::optional<ProblemRef> parse_problem_reference(std::string_view raw) {
    const auto first = raw.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return std::nullopt;
    }
    const auto last = raw.find_last_not_of(" \t\r\n");
    const std::string normalized(raw.substr(first, last - first + 1));

    std::size_t pos = 0;
    while (pos < normalized.size() && normalized[pos] >= '0' && normalized[pos] <= '9') {
        ++pos;
    }
    if (pos == 0) {
        return std::nullopt;
    }

    int contest_id = 0;
    const auto [ptr, ec] = std::from_chars(
        normalized.data(),
        normalized.data() + pos,
        contest_id
    );
    if (ec != std::errc{} || ptr != normalized.data() + pos || contest_id <= 0) {
        return std::nullopt;
    }

    std::string index = normalized.substr(pos);
    if (!index.empty() && index.front() == '/') {
        index.erase(index.begin());
    }
    if (index.empty()) {
        return std::nullopt;
    }
    for (char& ch : index) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return ProblemRef{contest_id, index};
}

std::int64_t count_lines(std::string_view content) {
    if (content.empty()) {
        return 0;
    }
    std::int64_t lines = 0;
    std::size_t start = 0;
    while (start < content.size()) {
        const auto pos = content.find('\n', start);
        ++lines;
        if (pos == std::string_view::npos) {
            break;
        }
        start = pos + 1;
    }
    return lines;
}

std::string content_hash(std::string_view content) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char ch : content) {
        hash ^= static_cast<std::uint64_t>(ch);
        hash *= 1099511628211ULL;
    }
    std::ostringstream out;
    out << std::hex << std::nouppercase << std::setfill('0') << std::setw(16) << hash;
    return out.str();
}

DiffStats compute_diff_stats(const std::string& old_content, const std::string& new_content) {
    DiffStats stats;
    stats.bytes = static_cast<std::int64_t>(new_content.size());
    const auto old_lines = split_lines(old_content);
    const auto new_lines = split_lines(new_content);
    stats.lines = static_cast<std::int64_t>(new_lines.size());

    const std::size_t n = old_lines.size();
    const std::size_t m = new_lines.size();

    auto record_added = [&](const std::string& line) {
        ++stats.added_lines;
        stats.added_chars += static_cast<int>(line.size());
        append_patch_line(stats.patch, '+', line);
    };
    auto record_removed = [&](const std::string& line) {
        ++stats.removed_lines;
        stats.removed_chars += static_cast<int>(line.size());
        append_patch_line(stats.patch, '-', line);
    };

    if (n == 0) {
        for (const auto& line : new_lines) {
            record_added(line);
        }
        return stats;
    }
    if (m == 0) {
        for (const auto& line : old_lines) {
            record_removed(line);
        }
        return stats;
    }

    if (n * m <= kMaxLcsCells) {
        std::vector<std::uint32_t> lcs((n + 1) * (m + 1), 0);
        auto at = [&](std::size_t i, std::size_t j) -> std::uint32_t& {
            return lcs[i * (m + 1) + j];
        };
        for (std::size_t i = n; i-- > 0;) {
            for (std::size_t j = m; j-- > 0;) {
                if (old_lines[i] == new_lines[j]) {
                    at(i, j) = at(i + 1, j + 1) + 1;
                } else {
                    at(i, j) = std::max(at(i + 1, j), at(i, j + 1));
                }
            }
        }
        std::size_t i = 0;
        std::size_t j = 0;
        while (i < n && j < m) {
            if (old_lines[i] == new_lines[j]) {
                ++i;
                ++j;
            } else if (at(i + 1, j) >= at(i, j + 1)) {
                record_removed(old_lines[i]);
                ++i;
            } else {
                record_added(new_lines[j]);
                ++j;
            }
        }
        while (i < n) {
            record_removed(old_lines[i]);
            ++i;
        }
        while (j < m) {
            record_added(new_lines[j]);
            ++j;
        }
        return stats;
    }

    // Large-file fallback: keep common prefix and suffix, treat the middle as replaced.
    std::size_t prefix = 0;
    while (prefix < n && prefix < m && old_lines[prefix] == new_lines[prefix]) {
        ++prefix;
    }
    std::size_t suffix = 0;
    while (suffix < n - prefix && suffix < m - prefix &&
           old_lines[n - 1 - suffix] == new_lines[m - 1 - suffix]) {
        ++suffix;
    }
    for (std::size_t i = prefix; i < n - suffix; ++i) {
        record_removed(old_lines[i]);
    }
    for (std::size_t j = prefix; j < m - suffix; ++j) {
        record_added(new_lines[j]);
    }
    return stats;
}

TimeAccounting compute_time_accounting(
    std::vector<std::int64_t> activity_times,
    std::int64_t started_at,
    std::int64_t ended_at,
    std::int64_t idle_threshold_seconds
) {
    TimeAccounting result;
    if (ended_at <= started_at) {
        return result;
    }
    if (activity_times.empty()) {
        result.idle_seconds = ended_at - started_at;
        return result;
    }
    std::sort(activity_times.begin(), activity_times.end());

    const std::int64_t threshold = std::max<std::int64_t>(0, idle_threshold_seconds);
    std::int64_t previous = started_at;
    for (std::int64_t ts : activity_times) {
        if (ts < started_at || ts > ended_at) {
            continue;
        }
        const std::int64_t gap = ts - previous;
        if (gap <= threshold) {
            result.active_seconds += gap;
        } else {
            result.idle_seconds += gap;
        }
        previous = ts;
    }
    const std::int64_t tail = ended_at - previous;
    if (tail >= 0) {
        if (tail <= threshold) {
            result.active_seconds += tail;
        } else {
            result.idle_seconds += tail;
        }
    }
    return result;
}

namespace {

SessionSummary summarize_filtered(
    std::int64_t started_at,
    std::int64_t ended_at,
    const std::vector<SessionEvent>& events,
    const std::vector<SessionFile>& files,
    std::size_t snapshot_count,
    std::int64_t idle_threshold_seconds
) {
    SessionSummary summary;
    ended_at = std::max(started_at, ended_at);
    summary.duration_seconds = std::max<std::int64_t>(0, ended_at - started_at);
    summary.snapshot_count = snapshot_count;

    std::vector<std::int64_t> activity_times;
    for (const auto& event : events) {
        switch (event.kind) {
        case SessionEventKind::Change:
            ++summary.edit_count;
            summary.added_lines += event.added_lines;
            summary.removed_lines += event.removed_lines;
            summary.added_chars += event.added_chars;
            summary.removed_chars += event.removed_chars;
            activity_times.push_back(event.ts);
            break;
        case SessionEventKind::Save:
            ++summary.save_count;
            activity_times.push_back(event.ts);
            break;
        default:
            break;
        }
    }

    const auto accounting = compute_time_accounting(
        std::move(activity_times),
        started_at,
        ended_at,
        idle_threshold_seconds
    );
    summary.active_seconds = accounting.active_seconds;
    summary.idle_seconds = accounting.idle_seconds;

    for (const auto& file : files) {
        summary.start_bytes += file.start_bytes;
        summary.end_bytes += file.end_bytes;
        summary.end_lines += file.end_lines;
    }
    return summary;
}

} // namespace

SessionSummary compute_session_summary(
    const Session& session,
    const std::vector<SessionEvent>& events,
    const std::vector<SessionFile>& files,
    std::size_t snapshot_count,
    std::int64_t idle_threshold_seconds
) {
    const std::int64_t ended_at = session.ended_at.value_or(session.started_at);
    return summarize_filtered(
        session.started_at,
        ended_at,
        events,
        files,
        snapshot_count,
        idle_threshold_seconds
    );
}

SessionSummary compute_segment_summary(
    const SessionSegment& segment,
    const std::vector<SessionEvent>& events,
    const std::vector<SessionFile>& files,
    std::size_t snapshot_count,
    std::int64_t idle_threshold_seconds
) {
    std::set<int> segment_file_ids;
    for (const auto& event : events) {
        if (event.segment_id && *event.segment_id == segment.id && event.file_id) {
            segment_file_ids.insert(*event.file_id);
        }
    }
    std::vector<SessionFile> segment_files;
    for (const auto& file : files) {
        if ((file.segment_id && *file.segment_id == segment.id) ||
            segment_file_ids.count(file.id) != 0) {
            segment_files.push_back(file);
        }
    }
    std::vector<SessionEvent> segment_events;
    for (const auto& event : events) {
        bool belongs = false;
        if (event.segment_id) {
            belongs = *event.segment_id == segment.id;
        } else if (event.file_id) {
            for (const auto& file : segment_files) {
                if (file.id == *event.file_id) {
                    belongs = true;
                    break;
                }
            }
        }
        if (belongs) {
            segment_events.push_back(event);
        }
    }

    std::int64_t ended_at = segment.ended_at.value_or(segment.started_at);
    for (const auto& event : segment_events) {
        ended_at = std::max(ended_at, event.ts);
    }
    for (const auto& file : segment_files) {
        ended_at = std::max(ended_at, file.last_seen);
    }
    return summarize_filtered(
        segment.started_at,
        ended_at,
        segment_events,
        segment_files,
        snapshot_count,
        idle_threshold_seconds
    );
}

SessionSubmissionStats compute_submission_stats(
    const Session& session,
    const std::vector<SessionSubmission>& submissions
) {
    SessionSubmissionStats stats;
    for (const auto& submission : submissions) {
        ++stats.submission_count;
        if (submission.solved()) {
            ++stats.ok_count;
        }
        const std::int64_t offset = std::max<std::int64_t>(
            0,
            submission.creation_time_seconds - session.started_at
        );
        if (!stats.first_submission_offset_seconds ||
            offset < *stats.first_submission_offset_seconds) {
            stats.first_submission_offset_seconds = offset;
        }
        if (!stats.last_submission_offset_seconds ||
            offset > *stats.last_submission_offset_seconds) {
            stats.last_submission_offset_seconds = offset;
        }
        if (submission.solved() &&
            (!stats.first_ok_offset_seconds || offset < *stats.first_ok_offset_seconds)) {
            stats.first_ok_offset_seconds = offset;
        }
    }
    stats.solved = stats.ok_count > 0;
    return stats;
}

std::int64_t choose_session_bucket_seconds(std::int64_t duration_seconds) {
    if (duration_seconds <= 10 * 60) {
        return 10;
    }
    if (duration_seconds <= 30 * 60) {
        return 30;
    }
    if (duration_seconds <= 60 * 60) {
        return 60;
    }
    if (duration_seconds <= 3 * 60 * 60) {
        return 5 * 60;
    }
    return 15 * 60;
}

SessionTimeline build_session_timeline(
    const Session& session,
    const std::vector<SessionEvent>& events,
    const std::vector<SessionSubmission>& submissions,
    const std::vector<SessionSnapshot>& snapshots,
    std::int64_t bucket_seconds,
    std::int64_t idle_threshold_seconds
) {
    SessionTimeline timeline;
    timeline.started_at = session.started_at;

    std::int64_t max_ts = session.started_at;
    for (const auto& event : events) {
        max_ts = std::max(max_ts, event.ts);
    }
    for (const auto& submission : submissions) {
        max_ts = std::max(max_ts, submission.creation_time_seconds);
    }
    for (const auto& snapshot : snapshots) {
        max_ts = std::max(max_ts, snapshot.ts);
    }
    timeline.ended_at = session.ended_at.value_or(max_ts);
    if (timeline.ended_at < timeline.started_at) {
        timeline.ended_at = timeline.started_at;
    }

    const std::int64_t duration = timeline.ended_at - timeline.started_at;
    timeline.bucket_seconds = bucket_seconds > 0
        ? bucket_seconds
        : choose_session_bucket_seconds(duration);
    if (timeline.bucket_seconds <= 0) {
        timeline.bucket_seconds = 10;
    }

    const std::int64_t bucket_count =
        std::max<std::int64_t>(1, (duration + timeline.bucket_seconds - 1) / timeline.bucket_seconds);
    timeline.buckets.assign(static_cast<std::size_t>(bucket_count), SessionBucket{});
    for (std::size_t i = 0; i < timeline.buckets.size(); ++i) {
        timeline.buckets[i].start_time =
            timeline.started_at + static_cast<std::int64_t>(i) * timeline.bucket_seconds;
        timeline.buckets[i].idle = true;
    }

    auto bucket_index = [&](std::int64_t ts) -> std::size_t {
        if (ts <= timeline.started_at) {
            return 0;
        }
        const std::int64_t index = (ts - timeline.started_at) / timeline.bucket_seconds;
        return static_cast<std::size_t>(std::clamp<std::int64_t>(
            index,
            0,
            static_cast<std::int64_t>(timeline.buckets.size()) - 1
        ));
    };

    std::vector<std::int64_t> activity_times;
    for (const auto& event : events) {
        if (event.kind == SessionEventKind::Change) {
            auto& bucket = timeline.buckets[bucket_index(event.ts)];
            ++bucket.edits;
            bucket.added_lines += event.added_lines;
            bucket.removed_lines += event.removed_lines;
            bucket.changed_chars += event.added_chars + event.removed_chars;
            bucket.idle = false;
            activity_times.push_back(event.ts);
        } else if (event.kind == SessionEventKind::Save) {
            activity_times.push_back(event.ts);
        }
    }

    if (!activity_times.empty()) {
        std::sort(activity_times.begin(), activity_times.end());
        std::int64_t previous = timeline.started_at;
        for (std::int64_t ts : activity_times) {
            const std::int64_t gap = ts - previous;
            if (gap > idle_threshold_seconds) {
                timeline.idle_spans.push_back(IdleSpan{previous, ts});
            }
            previous = ts;
        }
        if (timeline.ended_at - previous > idle_threshold_seconds) {
            timeline.idle_spans.push_back(IdleSpan{previous, timeline.ended_at});
        }
    } else if (duration > idle_threshold_seconds) {
        timeline.idle_spans.push_back(IdleSpan{timeline.started_at, timeline.ended_at});
    }

    for (const auto& submission : submissions) {
        SessionMarker marker;
        marker.timestamp = submission.creation_time_seconds;
        marker.label = submission.verdict;
        marker.id = submission.submission_id;
        timeline.submissions.push_back(std::move(marker));
    }
    std::sort(timeline.submissions.begin(), timeline.submissions.end(),
        [](const SessionMarker& lhs, const SessionMarker& rhs) {
            return lhs.timestamp < rhs.timestamp;
        });

    for (const auto& snapshot : snapshots) {
        SessionMarker marker;
        marker.timestamp = snapshot.ts;
        marker.label = snapshot_trigger_to_string(snapshot.trigger);
        marker.id = snapshot.id;
        timeline.snapshots.push_back(std::move(marker));
    }
    std::sort(timeline.snapshots.begin(), timeline.snapshots.end(),
        [](const SessionMarker& lhs, const SessionMarker& rhs) {
            return lhs.timestamp < rhs.timestamp;
        });

    return timeline;
}

std::string detect_language(const std::string& path) {
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos) {
        return "";
    }
    const std::string ext = lower_ascii(path.substr(dot + 1));
    static const std::unordered_map<std::string, std::string> kLanguages = {
        {"cpp", "cpp"},
        {"cc", "cpp"},
        {"cxx", "cpp"},
        {"c++", "cpp"},
        {"h", "cpp"},
        {"hpp", "cpp"},
        {"c", "c"},
        {"py", "python"},
        {"rs", "rust"},
        {"java", "java"},
        {"go", "go"},
        {"kt", "kotlin"},
        {"kts", "kotlin"},
        {"js", "javascript"},
        {"ts", "typescript"},
        {"cs", "csharp"},
        {"rb", "ruby"},
        {"hs", "haskell"},
    };
    const auto it = kLanguages.find(ext);
    return it != kLanguages.end() ? it->second : ext;
}

} // namespace cfrc
