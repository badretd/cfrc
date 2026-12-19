// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/ui/commands.hpp"

#include "cfrc/domain/feedback.hpp"
#include "cfrc/domain/session.hpp"
#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/services/feedback_service.hpp"
#include "cfrc/services/session_service.hpp"
#include "cfrc/ui/chart.hpp"
#include "cfrc/ui/format.hpp"
#include "cfrc/ui/session_chart.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace cfrc {

namespace {

std::string format_session_timestamp(std::int64_t seconds) {
    if (seconds <= 0) {
        return "-";
    }
    const auto sys_time = std::chrono::system_clock::time_point{std::chrono::seconds{seconds}};
    const auto day_point = std::chrono::floor<std::chrono::days>(sys_time);
    const std::chrono::year_month_day date{day_point};
    const std::chrono::hh_mm_ss time{sys_time - day_point};
    std::ostringstream out;
    out << std::setfill('0') << std::setw(4) << static_cast<int>(date.year()) << '-'
        << std::setw(2) << static_cast<unsigned>(date.month()) << '-'
        << std::setw(2) << static_cast<unsigned>(date.day()) << ' '
        << std::setw(2) << time.hours().count() << ':'
        << std::setw(2) << time.minutes().count() << ':'
        << std::setw(2) << time.seconds().count();
    return out.str();
}

std::string format_clock(int64_t seconds) {
    if (seconds < 0) {
        seconds = 0;
    }
    const int64_t hours = seconds / 3600;
    const int64_t minutes = (seconds % 3600) / 60;
    const int64_t secs = seconds % 60;
    std::ostringstream out;
    if (hours > 0) {
        out << std::setfill('0') << std::setw(2) << hours << ':'
            << std::setw(2) << minutes << ':' << std::setw(2) << secs;
    } else {
        out << std::setfill('0') << std::setw(2) << minutes << ':'
            << std::setw(2) << secs;
    }
    return out.str();
}

std::string format_duration(std::int64_t seconds) {
    if (seconds < 0) {
        seconds = 0;
    }
    const std::int64_t hours = seconds / 3600;
    const std::int64_t minutes = (seconds % 3600) / 60;
    const std::int64_t secs = seconds % 60;
    std::ostringstream out;
    if (hours > 0) {
        out << hours << "h " << minutes << "m";
    } else if (minutes > 0) {
        out << minutes << "m " << secs << "s";
    } else {
        out << secs << "s";
    }
    return out.str();
}

std::string segment_problem_label(const SessionSegment& segment) {
    if (segment.contest_id && !segment.problem_index.empty()) {
        return std::to_string(*segment.contest_id) + segment.problem_index;
    }
    if (!segment.label.empty()) {
        return segment.label;
    }
    return "freeform";
}

bool stdin_is_tty() {
#ifdef _WIN32
    return _isatty(_fileno(stdin)) != 0;
#else
    return isatty(STDIN_FILENO) != 0;
#endif
}

bool confirm_prompt(const std::string& prompt) {
    std::cout << prompt << " [y/N]: " << std::flush;
    std::string answer;
    if (!std::getline(std::cin, answer)) {
        return false;
    }
    return !answer.empty() && (answer.front() == 'y' || answer.front() == 'Y');
}

std::string resolve_handle(const GlobalOptions& global_opts, const std::string& explicit_handle) {
    if (!explicit_handle.empty()) {
        return explicit_handle;
    }
    const auto& cfg = global_opts.get_config();
    if (cfg.handle && !cfg.handle->empty()) {
        return *cfg.handle;
    }
    return "";
}

std::string join_strings(const std::vector<std::string>& parts, const std::string& sep) {
    std::string result;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) {
            result += sep;
        }
        result += parts[i];
    }
    return result;
}

nlohmann::json summary_to_json(const SessionSummary& summary) {
    return {
        {"duration_seconds", summary.duration_seconds},
        {"active_seconds", summary.active_seconds},
        {"idle_seconds", summary.idle_seconds},
        {"edit_count", summary.edit_count},
        {"save_count", summary.save_count},
        {"snapshot_count", summary.snapshot_count},
        {"added_lines", summary.added_lines},
        {"removed_lines", summary.removed_lines},
        {"added_chars", summary.added_chars},
        {"removed_chars", summary.removed_chars},
        {"start_bytes", summary.start_bytes},
        {"end_bytes", summary.end_bytes},
        {"end_lines", summary.end_lines},
    };
}

nlohmann::json timeline_to_json(const SessionTimeline& timeline) {
    nlohmann::json output;
    output["started_at"] = timeline.started_at;
    output["ended_at"] = timeline.ended_at;
    output["bucket_seconds"] = timeline.bucket_seconds;
    output["buckets"] = nlohmann::json::array();
    for (const auto& bucket : timeline.buckets) {
        output["buckets"].push_back({
            {"start_time", bucket.start_time},
            {"edits", bucket.edits},
            {"added_lines", bucket.added_lines},
            {"removed_lines", bucket.removed_lines},
            {"changed_chars", bucket.changed_chars},
            {"idle", bucket.idle},
        });
    }
    output["submissions"] = nlohmann::json::array();
    for (const auto& marker : timeline.submissions) {
        output["submissions"].push_back({
            {"timestamp", marker.timestamp},
            {"label", marker.label},
            {"id", marker.id},
        });
    }
    output["snapshots"] = nlohmann::json::array();
    for (const auto& marker : timeline.snapshots) {
        output["snapshots"].push_back({
            {"timestamp", marker.timestamp},
            {"label", marker.label},
            {"id", marker.id},
        });
    }
    output["idle_spans"] = nlohmann::json::array();
    for (const auto& span : timeline.idle_spans) {
        output["idle_spans"].push_back({
            {"start_time", span.start_time},
            {"end_time", span.end_time},
        });
    }
    return output;
}

nlohmann::json session_details_to_json(const SessionDetails& details, const Config& cfg) {
    const auto& session = details.session;
    nlohmann::json output;
    output["id"] = session.id;
    output["handle"] = session.handle;
    output["mode"] = session_mode_to_string(session.mode);
    output["label"] = session.label;
    output["started_at"] = session.started_at;
    output["ended_at"] = session.ended_at ? nlohmann::json(*session.ended_at) : nlohmann::json(nullptr);
    output["status"] = session_status_to_string(session.status);
    output["retention"] = retention_mode_to_string(session.retention);
    output["note"] = session.note;
    output["active_seconds"] = session.active_seconds;
    output["idle_seconds"] = session.idle_seconds;
    output["summary"] = summary_to_json(details.summary);
    output["submission_stats"] = {
        {"submission_count", details.submission_stats.submission_count},
        {"ok_count", details.submission_stats.ok_count},
        {"solved", details.submission_stats.solved},
        {"first_submission_offset_seconds",
         details.submission_stats.first_submission_offset_seconds
             ? nlohmann::json(*details.submission_stats.first_submission_offset_seconds)
             : nlohmann::json(nullptr)},
        {"last_submission_offset_seconds",
         details.submission_stats.last_submission_offset_seconds
             ? nlohmann::json(*details.submission_stats.last_submission_offset_seconds)
             : nlohmann::json(nullptr)},
        {"first_ok_offset_seconds",
         details.submission_stats.first_ok_offset_seconds
             ? nlohmann::json(*details.submission_stats.first_ok_offset_seconds)
             : nlohmann::json(nullptr)},
    };
    output["timeline"] = timeline_to_json(details.timeline);

    output["segments"] = nlohmann::json::array();
    for (const auto& segment : details.segments) {
        std::size_t segment_snapshots = 0;
        for (const auto& snapshot : details.snapshots) {
            if (snapshot.segment_id && *snapshot.segment_id == segment.id) {
                ++segment_snapshots;
            }
        }
        const auto segment_summary = compute_segment_summary(
            segment,
            details.events,
            details.files,
            segment_snapshots,
            cfg.session.idle_threshold_seconds
        );
        nlohmann::json item;
        item["id"] = segment.id;
        item["contest_id"] = segment.contest_id
            ? nlohmann::json(*segment.contest_id)
            : nlohmann::json(nullptr);
        item["problem_index"] = segment.problem_index.empty()
            ? nlohmann::json(nullptr)
            : nlohmann::json(segment.problem_index);
        item["problem_name"] = segment.problem_name;
        item["problem_rating"] = segment.problem_rating
            ? nlohmann::json(*segment.problem_rating)
            : nlohmann::json(nullptr);
        item["label"] = segment.label;
        item["started_at"] = segment.started_at;
        item["ended_at"] = segment.ended_at
            ? nlohmann::json(*segment.ended_at)
            : nlohmann::json(nullptr);
        item["source"] = segment.source;
        item["confidence"] = segment.confidence;
        item["confirmed"] = segment.confirmed;
        item["status"] = segment.status;
        item["summary"] = summary_to_json(segment_summary);
        output["segments"].push_back(std::move(item));
    }
    output["files"] = nlohmann::json::array();
    for (const auto& file : details.files) {
        output["files"].push_back({
            {"id", file.id},
            {"segment_id", file.segment_id ? nlohmann::json(*file.segment_id) : nlohmann::json(nullptr)},
            {"path", file.path},
            {"language", file.language},
            {"first_seen", file.first_seen},
            {"last_seen", file.last_seen},
            {"initial_hash", file.initial_hash},
            {"final_hash", file.final_hash},
            {"start_bytes", file.start_bytes},
            {"end_bytes", file.end_bytes},
            {"end_lines", file.end_lines},
            {"active", file.active},
        });
    }
    output["submissions"] = nlohmann::json::array();
    for (const auto& submission : details.submissions) {
        output["submissions"].push_back({
            {"submission_id", submission.submission_id},
            {"segment_id", submission.segment_id
                ? nlohmann::json(*submission.segment_id)
                : nlohmann::json(nullptr)},
            {"verdict", submission.verdict},
            {"creation_time_seconds", submission.creation_time_seconds},
            {"source", submission.source},
        });
    }
    output["events"] = nlohmann::json::array();
    for (const auto& event : details.events) {
        output["events"].push_back({
            {"id", event.id},
            {"ts", event.ts},
            {"kind", session_event_kind_to_string(event.kind)},
            {"segment_id", event.segment_id
                ? nlohmann::json(*event.segment_id)
                : nlohmann::json(nullptr)},
            {"file_id", event.file_id ? nlohmann::json(*event.file_id) : nlohmann::json(nullptr)},
            {"file_path", event.file_path},
            {"added_lines", event.added_lines},
            {"removed_lines", event.removed_lines},
            {"added_chars", event.added_chars},
            {"removed_chars", event.removed_chars},
            {"bytes", event.bytes},
            {"lines", event.lines},
            {"snapshot_id", event.snapshot_id
                ? nlohmann::json(*event.snapshot_id)
                : nlohmann::json(nullptr)},
            {"submission_id", event.submission_id
                ? nlohmann::json(*event.submission_id)
                : nlohmann::json(nullptr)},
            {"meta", event.meta},
        });
    }
    output["snapshots"] = nlohmann::json::array();
    for (const auto& snapshot : details.snapshots) {
        output["snapshots"].push_back({
            {"id", snapshot.id},
            {"ts", snapshot.ts},
            {"segment_id", snapshot.segment_id
                ? nlohmann::json(*snapshot.segment_id)
                : nlohmann::json(nullptr)},
            {"file_id", snapshot.file_id
                ? nlohmann::json(*snapshot.file_id)
                : nlohmann::json(nullptr)},
            {"trigger", snapshot_trigger_to_string(snapshot.trigger)},
            {"label", snapshot.label},
            {"hash", snapshot.hash},
            {"size_bytes", snapshot.size_bytes},
            {"lines", snapshot.lines},
            {"has_content", snapshot.has_content || snapshot.content.has_value()},
            {"submission_id", snapshot.submission_id
                ? nlohmann::json(*snapshot.submission_id)
                : nlohmann::json(nullptr)},
        });
    }
    return output;
}

void print_session_details(const SessionDetails& details) {
    const auto& session = details.session;
    const auto& summary = details.summary;
    std::cout << "Session " << session.id << "  ·  "
              << session_mode_to_string(session.mode) << "  ·  "
              << session_status_to_string(session.status);
    if (!session.label.empty()) {
        std::cout << "  ·  " << session.label;
    }
    std::cout << '\n';
    if (!details.segments.empty()) {
        std::cout << "Problem";
        if (details.segments.size() > 1) {
            std::cout << "s";
        }
        std::cout << ':';
        for (std::size_t i = 0; i < details.segments.size(); ++i) {
            if (i > 0) {
                std::cout << ',';
            }
            const auto& segment = details.segments[i];
            std::cout << ' ' << segment_problem_label(segment);
            if (!segment.problem_name.empty()) {
                std::cout << " (" << segment.problem_name << ")";
            }
        }
        std::cout << '\n';
    }
    for (const auto& file : details.files) {
        std::cout << "File: " << file.path;
        if (!file.language.empty()) {
            std::cout << "  (" << file.language << ")";
        }
        std::cout << '\n';
    }
    std::cout << "Started: " << format_session_timestamp(session.started_at);
    if (session.ended_at) {
        std::cout << "  ·  Ended: " << format_session_timestamp(*session.ended_at);
    }
    std::cout << '\n';
    std::cout << "Duration: " << format_duration(summary.duration_seconds)
              << "  ·  Active: " << format_duration(summary.active_seconds)
              << "  ·  Idle: " << format_duration(summary.idle_seconds) << '\n';
    std::cout << "Edits: " << summary.edit_count
              << "  ·  Snapshots: " << summary.snapshot_count
              << "  ·  Lines: +" << summary.added_lines << " -" << summary.removed_lines
              << "  ·  Bytes: " << summary.start_bytes << " -> " << summary.end_bytes
              << " (" << summary.end_lines << " lines)\n";
    if (details.submission_stats.submission_count > 0) {
        std::cout << "Submissions: " << details.submission_stats.submission_count
                  << "  ·  Verdict: "
                  << (details.submission_stats.solved ? "solved" : "unsolved");
        if (details.submission_stats.first_ok_offset_seconds) {
            std::cout << "  ·  First AC: "
                      << format_clock(*details.submission_stats.first_ok_offset_seconds);
        }
        std::cout << '\n';
    }
    std::cout << "Retention: " << retention_mode_to_string(session.retention) << '\n';
}

std::int64_t edits_before_submission(
    const SessionDetails& details,
    const SessionSubmission& submission
) {
    std::int64_t count = 0;
    for (const auto& event : details.events) {
        if (event.kind != SessionEventKind::Change) {
            continue;
        }
        if (submission.segment_id && event.segment_id &&
            *event.segment_id != *submission.segment_id) {
            continue;
        }
        if (event.ts <= submission.creation_time_seconds) {
            ++count;
        }
    }
    return count;
}

void print_session_show(const SessionDetails& details, const Config& cfg, bool show_segments,
                        const std::string& ascii, int width, int height, int last, bool color) {
    print_session_details(details);
    std::cout << '\n';
    std::cout << "Activity (edits per " << details.timeline.bucket_seconds << "s bucket)\n";
    SessionChartOptions chart_options;
    chart_options.width = width > 0 ? width : terminal_width(80);
    chart_options.height = height;
    chart_options.ascii = ascii == "ascii";
    chart_options.color = color;
    for (const auto& line : render_session_timeline(details.timeline, chart_options)) {
        std::cout << line << '\n';
    }

    std::vector<SessionSubmission> submissions = details.submissions;
    if (last > 0 && static_cast<int>(submissions.size()) > last) {
        submissions.erase(submissions.begin(), submissions.end() - last);
    }
    if (!submissions.empty()) {
        std::cout << '\n' << "Submissions\n";
        for (const auto& submission : submissions) {
            const std::int64_t offset = submission.creation_time_seconds - details.session.started_at;
            std::cout << "  " << format_session_timestamp(submission.creation_time_seconds)
                      << "  " << ui::pad_right(submission.verdict, 14)
                      << "  +" << format_clock(offset)
                      << "  " << edits_before_submission(details, submission)
                      << " edits before\n";
        }
    } else if (details.session.status == SessionStatus::Completed ||
               details.session.status == SessionStatus::Interrupted) {
        std::cout << '\n' << "No submissions linked. Run `cfrc session sync "
                  << details.session.id << "`.\n";
    }

    std::vector<SessionSnapshot> snapshots = details.snapshots;
    if (last > 0 && static_cast<int>(snapshots.size()) > last) {
        snapshots.erase(snapshots.begin(), snapshots.end() - last);
    }
    if (!snapshots.empty()) {
        std::cout << '\n' << "Snapshots\n";
        for (const auto& snapshot : snapshots) {
            std::cout << "  " << ui::pad_left(std::to_string(snapshot.id), 4) << "  "
                      << format_session_timestamp(snapshot.ts) << "  "
                      << ui::pad_right(snapshot_trigger_to_string(snapshot.trigger), 10) << "  "
                      << ui::pad_right(snapshot.label, 14) << "  "
                      << ui::pad_left(std::to_string(snapshot.lines) + " lines", 10) << "  "
                      << ui::pad_left(std::to_string(snapshot.size_bytes) + " B", 9) << "  "
                      << ((snapshot.has_content || snapshot.content.has_value()) ? "stored" : "pruned");
            if (snapshot.submission_id) {
                std::cout << "  submission " << *snapshot.submission_id;
            }
            std::cout << '\n';
        }
    }

    if (details.segments.size() > 1 || show_segments) {
        std::cout << '\n' << "Segments\n";
        std::cout << "  " << ui::pad_right("ID", 4) << "  "
                  << ui::pad_right("Problem", 12) << "  "
                  << ui::pad_left("Edits", 6) << "  "
                  << ui::pad_left("Active", 9) << "  "
                  << ui::pad_left("Lines", 10) << "  "
                  << ui::pad_right("Status", 10) << "  "
                  << ui::pad_right("Source", 10) << "  Files\n";
        for (const auto& segment : details.segments) {
            std::size_t segment_snapshots = 0;
            for (const auto& snapshot : details.snapshots) {
                if (snapshot.segment_id && *snapshot.segment_id == segment.id) {
                    ++segment_snapshots;
                }
            }
            const auto summary = compute_segment_summary(
                segment,
                details.events,
                details.files,
                segment_snapshots,
                cfg.session.idle_threshold_seconds
            );
            std::size_t file_count = 0;
            for (const auto& file : details.files) {
                if (file.segment_id && *file.segment_id == segment.id) {
                    ++file_count;
                }
            }
            std::cout << "  " << ui::pad_left(std::to_string(segment.id), 4) << "  "
                      << ui::pad_right(
                             ui::truncate_text(segment_problem_label(segment), 12), 12)
                      << "  " << ui::pad_left(std::to_string(summary.edit_count), 6)
                      << "  " << ui::pad_left(format_duration(summary.active_seconds), 9)
                      << "  " << ui::pad_left(
                             "+" + std::to_string(summary.added_lines) + "/-" +
                                 std::to_string(summary.removed_lines),
                             10)
                      << "  " << ui::pad_right(ui::truncate_text(segment.status, 10), 10)
                      << "  " << ui::pad_right(ui::truncate_text(segment.source, 10), 10)
                      << "  " << file_count << '\n';
        }
    }
}

bool split_mapping(const std::string& spec, std::string& problem_text, std::string& file_text) {
    const auto eq = spec.find('=');
    if (eq == std::string::npos) {
        return false;
    }
    problem_text = spec.substr(0, eq);
    file_text = spec.substr(eq + 1);
    return !problem_text.empty() && !file_text.empty();
}

std::filesystem::path resolve_problem_file_in_dir(
    const std::filesystem::path& dir,
    const ProblemRef& problem
) {
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec) || !std::filesystem::is_directory(dir, ec)) {
        throw ConfigError("Directory does not exist: " + dir.string());
    }
    const std::string contest = std::to_string(problem.contest_id);
    const std::string index_lower = [&]() {
        std::string value = problem.index;
        for (char& ch : value) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        return value;
    }();
    auto normalize_name = [](std::string value) {
        for (char& ch : value) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        return value;
    };
    const std::vector<std::string> wanted_stems = {
        normalize_name(contest + problem.index),
        normalize_name(contest + "_" + problem.index),
        normalize_name(contest + "-" + problem.index),
    };

    std::vector<std::filesystem::path> candidates;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) {
            break;
        }
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const auto stem = normalize_name(entry.path().stem().string());
        if (std::find(wanted_stems.begin(), wanted_stems.end(), stem) != wanted_stems.end()) {
            candidates.push_back(entry.path());
        }
    }
    // Also support <dir>/<contest>/<index>.* layout.
    const auto contest_dir = dir / contest;
    if (std::filesystem::is_directory(contest_dir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(contest_dir, ec)) {
            if (ec) {
                break;
            }
            if (!entry.is_regular_file(ec)) {
                continue;
            }
            if (normalize_name(entry.path().stem().string()) == index_lower) {
                candidates.push_back(entry.path());
            }
        }
    }
    std::sort(candidates.begin(), candidates.end());
    if (candidates.empty()) {
        throw ConfigError(
            "Could not find a file for " + contest + problem.index + " in " + dir.string()
        );
    }
    if (candidates.size() > 1) {
        std::vector<std::string> names;
        for (const auto& candidate : candidates) {
            names.push_back(candidate.string());
        }
        throw ConfigError(
            "Multiple files match " + contest + problem.index + " in " + dir.string() +
            ": " + join_strings(names, ", ") + ". Use --map PROBLEM=FILE."
        );
    }
    return candidates.front();
}

void print_snapshot_content(const SessionSnapshot& snapshot) {
    if (!snapshot.content) {
        throw SessionError(
            "Snapshot " + std::to_string(snapshot.id) +
            " has no stored content (pruned by retention mode or exceeded size limit)"
        );
    }
    std::istringstream stream(*snapshot.content);
    std::string line;
    std::size_t line_number = 1;
    while (std::getline(stream, line)) {
        std::cout << std::setfill(' ') << std::setw(5) << line_number << " | " << line << '\n';
        ++line_number;
    }
    if (!snapshot.content->empty() && snapshot.content->back() == '\n') {
        // std::getline already emitted the final line before the trailing newline.
    }
}

std::int64_t parse_timestamp_arg(const std::string& raw, const std::string& name) {
    try {
        std::size_t consumed = 0;
        const auto value = std::stoll(raw, &consumed);
        if (consumed != raw.size()) {
            throw std::invalid_argument("trailing");
        }
        return value;
    } catch (...) {
        throw ConfigError("Invalid " + name + " timestamp '" + raw + "'");
    }
}

std::vector<int> parse_segment_id_list(const std::string& raw) {
    std::vector<int> result;
    std::size_t start = 0;
    while (start <= raw.size()) {
        const auto comma = raw.find(',', start);
        const auto end = comma == std::string::npos ? raw.size() : comma;
        std::string item = raw.substr(start, end - start);
        const auto first = item.find_first_not_of(" \t\r\n");
        if (first != std::string::npos) {
            item = item.substr(first);
            try {
                const int id = std::stoi(item);
                if (id <= 0) {
                    throw std::invalid_argument("non-positive");
                }
                result.push_back(id);
            } catch (...) {
                throw ConfigError("Invalid segment ID in '" + raw + "'");
            }
        }
        if (comma == std::string::npos) {
            break;
        }
        start = comma + 1;
    }
    if (result.empty()) {
        throw ConfigError("At least one segment ID is required");
    }
    return result;
}

std::vector<std::string> split_comma_list(const std::string& raw) {
    std::vector<std::string> result;
    std::size_t start = 0;
    while (start <= raw.size()) {
        const auto comma = raw.find(',', start);
        const auto end = comma == std::string::npos ? raw.size() : comma;
        std::string item = raw.substr(start, end - start);
        const auto first = item.find_first_not_of(" \t\r\n");
        if (first != std::string::npos) {
            const auto last = item.find_last_not_of(" \t\r\n");
            result.push_back(item.substr(first, last - first + 1));
        }
        if (comma == std::string::npos) {
            break;
        }
        start = comma + 1;
    }
    return result;
}

std::string render_session_markdown(const SessionDetails& details, const Config& cfg) {
    const auto& session = details.session;
    const auto& summary = details.summary;
    std::ostringstream out;
    out << "# Session " << session.id << "\n\n";
    out << "- Handle: `" << session.handle << "`\n";
    out << "- Mode: " << session_mode_to_string(session.mode) << "\n";
    out << "- Status: " << session_status_to_string(session.status) << "\n";
    out << "- Retention: " << retention_mode_to_string(session.retention) << "\n";
    if (!session.label.empty()) {
        out << "- Label: " << session.label << "\n";
    }
    if (!session.note.empty()) {
        out << "- Note: " << session.note << "\n";
    }
    out << "- Started: " << format_session_timestamp(session.started_at) << "\n";
    if (session.ended_at) {
        out << "- Ended: " << format_session_timestamp(*session.ended_at) << "\n";
    }
    out << "- Duration: " << format_duration(summary.duration_seconds)
        << " (active " << format_duration(summary.active_seconds)
        << ", idle " << format_duration(summary.idle_seconds) << ")\n";
    out << "- Edits: " << summary.edit_count << ", snapshots: " << summary.snapshot_count
        << ", lines: +" << summary.added_lines << " / -" << summary.removed_lines
        << ", bytes: " << summary.start_bytes << " -> " << summary.end_bytes << "\n\n";

    if (!details.segments.empty()) {
        out << "## Segments\n\n";
        out << "| ID | Problem | Label | Status | Source | Confidence | Confirmed | Edits | Lines |\n";
        out << "| --- | --- | --- | --- | --- | --- | --- | --- | --- |\n";
        for (const auto& segment : details.segments) {
            std::size_t segment_snapshots = 0;
            for (const auto& snapshot : details.snapshots) {
                if (snapshot.segment_id && *snapshot.segment_id == segment.id) {
                    ++segment_snapshots;
                }
            }
            const auto seg_summary = compute_segment_summary(
                segment, details.events, details.files, segment_snapshots,
                cfg.session.idle_threshold_seconds
            );
            out << "| " << segment.id << " | " << segment_problem_label(segment)
                << " | " << (segment.problem_name.empty() ? "-" : segment.problem_name)
                << " | " << segment.status << " | " << segment.source
                << " | " << segment.confidence << " | " << (segment.confirmed ? "yes" : "no")
                << " | " << seg_summary.edit_count << " | +" << seg_summary.added_lines
                << "/-" << seg_summary.removed_lines << " |\n";
        }
        out << "\n";
    }

    out << "## Timeline\n\n```\n";
    SessionChartOptions chart_options;
    chart_options.width = 80;
    chart_options.height = 4;
    chart_options.ascii = true;
    chart_options.color = false;
    for (const auto& line : render_session_timeline(details.timeline, chart_options)) {
        out << line << '\n';
    }
    out << "```\n\n";

    if (!details.submissions.empty()) {
        out << "## Submissions\n\n| Time | Verdict | Offset |\n| --- | --- | --- |\n";
        for (const auto& submission : details.submissions) {
            out << "| " << format_session_timestamp(submission.creation_time_seconds)
                << " | " << submission.verdict
                << " | +" << format_clock(
                       std::max<std::int64_t>(
                           0,
                           submission.creation_time_seconds - session.started_at))
                << " |\n";
        }
        out << "\n";
    }

    if (!details.snapshots.empty()) {
        out << "## Snapshots\n\n| ID | Time | Trigger | Label | Lines | Bytes | Stored |\n";
        out << "| --- | --- | --- | --- | --- | --- | --- |\n";
        for (const auto& snapshot : details.snapshots) {
            out << "| " << snapshot.id << " | " << format_session_timestamp(snapshot.ts)
                << " | " << snapshot_trigger_to_string(snapshot.trigger)
                << " | " << snapshot.label << " | " << snapshot.lines
                << " | " << snapshot.size_bytes
                << " | " << ((snapshot.has_content || snapshot.content.has_value()) ? "yes" : "pruned")
                << " |\n";
        }
        out << "\n";
    }

    if (!details.files.empty()) {
        out << "## Files\n\n";
        for (const auto& file : details.files) {
            out << "- `" << file.path << "` (" << file.language << ", "
                << file.end_lines << " lines, " << file.end_bytes << " bytes)\n";
        }
    }
    return out.str();
}

void print_segments_table(const SessionDetails& details, const Config& cfg) {
    std::cout << ui::pad_left("ID", 4) << "  "
              << ui::pad_right("Problem", 12) << "  "
              << ui::pad_right("Status", 10) << "  "
              << ui::pad_right("Source", 10) << "  "
              << ui::pad_right("Conf", 6) << "  "
              << ui::pad_right("Conf?", 5) << "  "
              << ui::pad_left("Edits", 5) << "  "
              << ui::pad_left("Active", 8) << "  "
              << "Label/Name\n";
    for (const auto& segment : details.segments) {
        std::size_t segment_snapshots = 0;
        for (const auto& snapshot : details.snapshots) {
            if (snapshot.segment_id && *snapshot.segment_id == segment.id) {
                ++segment_snapshots;
            }
        }
        const auto summary = compute_segment_summary(
            segment, details.events, details.files, segment_snapshots,
            cfg.session.idle_threshold_seconds
        );
        std::string extra = segment.label;
        if (!segment.problem_name.empty()) {
            if (!extra.empty()) {
                extra += " / ";
            }
            extra += segment.problem_name;
        }
        std::cout << ui::pad_left(std::to_string(segment.id), 4) << "  "
                  << ui::pad_right(ui::truncate_text(segment_problem_label(segment), 12), 12) << "  "
                  << ui::pad_right(ui::truncate_text(segment.status, 10), 10) << "  "
                  << ui::pad_right(ui::truncate_text(segment.source, 10), 10) << "  "
                  << ui::pad_right(ui::truncate_text(segment.confidence, 6), 6) << "  "
                  << ui::pad_right(segment.confirmed ? "yes" : "no", 5) << "  "
                  << ui::pad_left(std::to_string(summary.edit_count), 5) << "  "
                  << ui::pad_left(format_duration(summary.active_seconds), 8) << "  "
                  << extra << '\n';
    }
}


} // namespace

void setup_session_command(CLI::App& app, const GlobalOptions& global_opts) {
    auto* session = app.add_subcommand("session", "Track coding sessions and local file activity");
    session->fallthrough();
    session->require_subcommand(1);

    struct StartOptions {
        std::string handle;
        std::vector<std::string> targets;
        std::vector<std::string> maps;
        std::string file;
        std::string dir;
        std::string label;
        bool foreground = false;
    };
    auto start_opts = std::make_shared<StartOptions>();
    auto* start = session->add_subcommand("start", "Start tracking a session for problem file(s)");
    start->fallthrough();
    start->add_option("-u,--handle", start_opts->handle, "Codeforces handle (defaults to config)");
    start->add_option("problems", start_opts->targets,
        "Problem(s) or PROBLEM=FILE mapping(s), e.g. 1873E or 1873E=./e.cpp");
    start->add_option("--map", start_opts->maps, "Map PROBLEM=FILE (repeatable)")
        ->type_name("PROBLEM=FILE");
    start->add_option("-f,--file", start_opts->file, "Source file to watch (single-problem mode)")
        ->type_name("FILE");
    start->add_option("--dir", start_opts->dir, "Directory used to resolve problem files")
        ->type_name("DIR");
    start->add_option("--label", start_opts->label, "Optional session label");
    start->add_flag("--foreground", start_opts->foreground, "Run the watcher in the foreground");
    start->callback([start_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const std::string handle = resolve_handle(global_opts, start_opts->handle);
        if (handle.empty()) {
            throw ConfigError("No Codeforces handle configured. Pass --handle or run `cfrc init`.");
        }

        std::vector<SessionMappingOptions> mappings;
        auto add_mapping = [&](const std::string& problem_text, const std::filesystem::path& file) {
            const auto problem = parse_problem_reference(problem_text);
            if (!problem) {
                throw ConfigError(
                    "Invalid problem identifier '" + problem_text +
                    "'. Expected format like 1873E or 1873/E"
                );
            }
            SessionMappingOptions mapping;
            mapping.contest_id = problem->contest_id;
            mapping.problem_index = problem->index;
            mapping.files.push_back(file);
            mappings.push_back(std::move(mapping));
        };

        for (const auto& map_spec : start_opts->maps) {
            std::string problem_text;
            std::string file_text;
            if (!split_mapping(map_spec, problem_text, file_text)) {
                throw ConfigError(
                    "Invalid --map value '" + map_spec + "' (expected PROBLEM=FILE)"
                );
            }
            add_mapping(problem_text, file_text);
        }

        const bool has_maps = !start_opts->maps.empty();
        for (const auto& target : start_opts->targets) {
            std::string problem_text;
            std::string file_text;
            if (split_mapping(target, problem_text, file_text)) {
                add_mapping(problem_text, file_text);
                continue;
            }
            const auto problem = parse_problem_reference(target);
            if (!problem) {
                throw ConfigError(
                    "Invalid target '" + target + "'. Use a problem identifier like 1873E, "
                    "a PROBLEM=FILE mapping, or --map PROBLEM=FILE"
                );
            }
            if (!start_opts->file.empty() && start_opts->targets.size() == 1 && !has_maps &&
                start_opts->dir.empty()) {
                add_mapping(target, start_opts->file);
            } else if (!start_opts->dir.empty()) {
                const ProblemRef ref{problem->contest_id, problem->index};
                add_mapping(target, resolve_problem_file_in_dir(start_opts->dir, ref));
            } else if (!has_maps && start_opts->targets.size() == 1 && start_opts->file.empty() &&
                       start_opts->dir.empty()) {
                throw ConfigError("Missing file for '" + target + "'. Pass --file or --map.");
            } else {
                throw ConfigError(
                    "Cannot resolve file for '" + target +
                    "'. Use --map PROBLEM=FILE, PROBLEM=FILE, or --dir DIR."
                );
            }
        }

        if (mappings.empty()) {
            throw ConfigError(
                "No session target specified. Use `cfrc session start <problem> --file <file>` "
                "or `cfrc session start --map PROBLEM=FILE ...`"
            );
        }

        SessionStartOptions options;
        options.label = start_opts->label;
        options.mappings = std::move(mappings);
        const Session session = start_session(cfg, handle, options);

        auto print_started = [&](const std::string& mode_text) {
            if (!global_opts.json) {
                std::cout << "Started session " << session.id << " for "
                          << options.mappings.size()
                          << " mapping(s)  ·  " << mode_text << '\n';
            }
        };

        if (start_opts->foreground) {
            if (!global_opts.json) {
                std::cout << "Started session " << session.id << "  ·  watching "
                          << options.mappings.size() << " mapping(s)\n"
                          << "Watcher running in foreground; press Ctrl+C or run "
                          << "`cfrc session stop --handle " << handle << "` to stop.\n";
            }
            watch_session(cfg, session.id);
            const auto details = describe_session(cfg, session.id);
            if (global_opts.json) {
                if (details) {
                    std::cout << session_details_to_json(*details, cfg).dump(2) << '\n';
                }
            } else if (details) {
                std::cout << '\n';
                print_session_details(*details);
            }
            return;
        }

        bool launched_background = true;
        std::int64_t pid = 0;
        try {
            pid = spawn_background_watcher(session.id, global_opts.config_path);
        } catch (const std::exception& err) {
            launched_background = false;
            spdlog::warn(
                "Could not start background watcher ({}); falling back to foreground",
                err.what()
            );
        }

        if (launched_background) {
            if (global_opts.json) {
                const auto details = describe_session(cfg, session.id);
                if (details) {
                    std::cout << session_details_to_json(*details, cfg).dump(2) << '\n';
                }
            } else {
                print_started("background");
                std::cout << "Watching in background (pid " << pid
                          << "). Stop with `cfrc session stop --handle " << handle
                          << "` or `cfrc session stop --id " << session.id << "`.\n";
            }
            return;
        }

        if (!global_opts.json) {
            std::cout << "Started session " << session.id << "  ·  watching "
                      << options.mappings.size() << " mapping(s)\n"
                      << "Watcher running in foreground; press Ctrl+C or run "
                      << "`cfrc session stop --handle " << handle << "` to stop.\n";
        }
        watch_session(cfg, session.id);
        const auto details = describe_session(cfg, session.id);
        if (global_opts.json) {
            if (details) {
                std::cout << session_details_to_json(*details, cfg).dump(2) << '\n';
            }
        } else if (details) {
            std::cout << '\n';
            print_session_details(*details);
        }
    });

    // Internal hidden-ish command used by the detached background watcher.
    struct WatchOptions {
        std::string id;
    };
    auto watch_opts = std::make_shared<WatchOptions>();
    auto* watch = session->add_subcommand("__watch", "Internal background watcher");
    watch->fallthrough();
    watch->group("");
    watch->add_option("--id", watch_opts->id, "Session ID")->required();
    watch->callback([watch_opts, &global_opts]() {
        watch_session(global_opts.get_config(), watch_opts->id);
    });

    struct AddOptions {
        std::string id;
        std::string problem;
        std::string file;
        std::string label;
    };
    auto add_opts = std::make_shared<AddOptions>();
    auto* add = session->add_subcommand(
        "add",
        "Attach another problem/file to an active session (or switch a shared file)"
    );
    add->fallthrough();
    add->add_option("session-id", add_opts->id, "Session ID")->required();
    add->add_option("--problem", add_opts->problem, "Problem identifier like 1875C or 1875/C");
    add->add_option("-f,--file", add_opts->file, "Source file to add")->required()->type_name("FILE");
    add->add_option("--label", add_opts->label, "Optional segment label");
    add->callback([add_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        SessionMappingOptions mapping;
        if (!add_opts->problem.empty()) {
            const auto problem = parse_problem_reference(add_opts->problem);
            if (!problem) {
                throw ConfigError(
                    "Invalid problem identifier '" + add_opts->problem +
                    "'. Expected format like 1875C or 1875/C"
                );
            }
            mapping.contest_id = problem->contest_id;
            mapping.problem_index = problem->index;
        } else if (add_opts->label.empty()) {
            throw ConfigError("Pass --problem or --label for a freeform segment");
        }
        mapping.label = add_opts->label;
        mapping.files.push_back(add_opts->file);
        const auto segment = add_session_mapping(cfg, add_opts->id, mapping);
        if (global_opts.json) {
            std::cout << nlohmann::json{
                {"session_id", add_opts->id},
                {"segment_id", segment.id},
                {"problem", segment_problem_label(segment)},
            }.dump(2) << '\n';
        } else {
            std::cout << "Added mapping to session " << add_opts->id
                      << " as segment #" << segment.id << " ("
                      << segment_problem_label(segment) << ").\n";
        }
    });

    struct SwitchOptions {
        std::string id;
        std::string problem;
        std::string file;
    };
    auto switch_opts = std::make_shared<SwitchOptions>();
    auto* switch_cmd = session->add_subcommand(
        "switch",
        "Switch the active problem segment for a shared/single tracked file"
    );
    switch_cmd->fallthrough();
    switch_cmd->add_option("session-id", switch_opts->id, "Session ID")->required();
    switch_cmd->add_option("problem", switch_opts->problem,
        "Problem identifier like 1874B or 1874/B")->required();
    switch_cmd->add_option("-f,--file", switch_opts->file,
        "File to switch (required when the session tracks multiple files)")->type_name("FILE");
    switch_cmd->callback([switch_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const auto problem = parse_problem_reference(switch_opts->problem);
        if (!problem) {
            throw ConfigError(
                "Invalid problem identifier '" + switch_opts->problem +
                "'. Expected format like 1874B or 1874/B"
            );
        }
        const auto segment = switch_session_segment(
            cfg,
            switch_opts->id,
            problem->contest_id,
            problem->index,
            "",
            switch_opts->file
        );
        if (global_opts.json) {
            std::cout << nlohmann::json{
                {"session_id", switch_opts->id},
                {"segment_id", segment.id},
                {"problem", segment_problem_label(segment)},
            }.dump(2) << '\n';
        } else {
            std::cout << "Switched to segment #" << segment.id << " ("
                      << segment_problem_label(segment) << ") in session "
                      << switch_opts->id << ".\n";
        }
    });

    struct IdOptions {
        std::string handle;
        std::string id;
    };
    struct StopOptions {
        std::string handle;
        std::string id;
        std::string retention;
        bool no_sync = false;
    };
    auto stop_opts = std::make_shared<StopOptions>();
    auto* stop = session->add_subcommand("stop", "Stop the active session and finalize it");
    stop->fallthrough();
    stop->add_option("-u,--handle", stop_opts->handle, "Codeforces handle (defaults to config)");
    stop->add_option("--id", stop_opts->id, "Session ID (defaults to active session)");
    stop->add_option("--retention", stop_opts->retention,
        "Retention mode: all, submissions, activity, delete");
    stop->add_flag("--no-sync", stop_opts->no_sync, "Skip syncing submissions before stopping");
    stop->callback([stop_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const std::string handle = resolve_handle(global_opts, stop_opts->handle);
        std::optional<RetentionMode> retention;
        if (!stop_opts->retention.empty()) {
            retention = parse_retention_mode(stop_opts->retention);
            if (!retention) {
                throw ConfigError(
                    "Invalid retention mode '" + stop_opts->retention +
                    "'. Use all, submissions, activity, or delete"
                );
            }
        }
        const Session stopped = stop_session(
            cfg,
            handle,
            stop_opts->id,
            retention,
            !stop_opts->no_sync
        );
        const auto details = describe_session(cfg, stopped.id);
        if (global_opts.json) {
            if (details) {
                std::cout << session_details_to_json(*details, cfg).dump(2) << '\n';
            } else {
                std::cout << nlohmann::json{
                    {"id", stopped.id},
                    {"deleted", true},
                }.dump(2) << '\n';
            }
        } else if (details) {
            std::cout << "Stopped session " << stopped.id << '\n';
            print_session_details(*details);
        } else {
            std::cout << "Stopped and deleted session " << stopped.id << '\n';
        }
    });

    auto status_opts = std::make_shared<IdOptions>();
    auto* status = session->add_subcommand("status", "Show the active or selected session");
    status->fallthrough();
    status->add_option("-u,--handle", status_opts->handle, "Codeforces handle (defaults to config)");
    status->add_option("--id", status_opts->id, "Session ID (defaults to active session)");
    status->callback([status_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        std::optional<SessionDetails> details;
        if (!status_opts->id.empty()) {
            details = describe_session(cfg, status_opts->id);
        } else {
            const std::string handle = resolve_handle(global_opts, status_opts->handle);
            if (handle.empty()) {
                throw ConfigError("No Codeforces handle configured. Pass --handle or run `cfrc init`.");
            }
            details = describe_active_session(cfg, handle);
        }
        if (global_opts.json) {
            if (details) {
                std::cout << session_details_to_json(*details, cfg).dump(2) << '\n';
            } else {
                std::cout << "null\n";
            }
            return;
        }
        if (!details) {
            if (!status_opts->id.empty()) {
                std::cout << "Session not found: " << status_opts->id << '\n';
            } else {
                std::cout << "No active session.\n";
            }
            return;
        }
        print_session_details(*details);
    });

    struct ListOptions {
        std::string handle;
        int limit = 20;
    };
    auto list_opts = std::make_shared<ListOptions>();
    auto* list = session->add_subcommand("list", "List session history");
    list->fallthrough();
    list->add_option("-u,--handle", list_opts->handle, "Codeforces handle (defaults to config)");
    list->add_option("-n,--limit", list_opts->limit, "Maximum sessions to show")
        ->check(CLI::PositiveNumber);
    list->callback([list_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const std::string handle = resolve_handle(global_opts, list_opts->handle);
        if (handle.empty()) {
            throw ConfigError("No Codeforces handle configured. Pass --handle or run `cfrc init`.");
        }
        const auto sessions = list_sessions(cfg, handle, static_cast<std::size_t>(list_opts->limit));
        if (global_opts.json) {
            nlohmann::json output = nlohmann::json::array();
            for (const auto& session : sessions) {
                const auto details = describe_session(cfg, session.id);
                if (details) {
                    output.push_back(session_details_to_json(*details, cfg));
                }
            }
            std::cout << output.dump(2) << '\n';
            return;
        }
        if (sessions.empty()) {
            std::cout << "No sessions recorded for '" << handle << "'.\n";
            return;
        }
        std::cout << ui::pad_right("ID", 26) << "  "
                  << ui::pad_right("Started", 19) << "  "
                  << ui::pad_left("Duration", 9) << "  "
                  << ui::pad_right("Problem", 12) << "  "
                  << ui::pad_right("Status", 11) << "  "
                  << ui::pad_left("Edits", 5) << "  "
                  << ui::pad_left("Snaps", 5) << '\n';
        for (const auto& session : sessions) {
            const auto details = describe_session(cfg, session.id);
            if (!details) {
                continue;
            }
            const std::string problem = details->segments.empty()
                ? "-"
                : segment_problem_label(details->segments.front());
            std::cout << ui::pad_right(session.id, 26) << "  "
                      << ui::pad_right(format_session_timestamp(session.started_at), 19) << "  "
                      << ui::pad_left(format_duration(details->summary.duration_seconds), 9) << "  "
                      << ui::pad_right(ui::truncate_text(problem, 12), 12) << "  "
                      << ui::pad_right(session_status_to_string(session.status), 11) << "  "
                      << ui::pad_left(std::to_string(details->summary.edit_count), 5) << "  "
                      << ui::pad_left(std::to_string(details->summary.snapshot_count), 5) << '\n';
        }
    });

    struct ShowOptions {
        std::string id;
        bool segments = false;
        bool ascii = false;
        int width = 0;
        int height = 4;
        int last = 0;
    };
    auto show_opts = std::make_shared<ShowOptions>();
    auto* show = session->add_subcommand("show", "Show session summary, timeline and tables");
    show->fallthrough();
    show->add_option("session-id", show_opts->id, "Session ID")->required();
    show->add_flag("--segments", show_opts->segments, "Show detailed per-segment breakdown");
    show->add_flag("--ascii", show_opts->ascii, "Use ASCII timeline chart");
    show->add_option("--width", show_opts->width, "Chart width")->check(CLI::PositiveNumber);
    show->add_option("--height", show_opts->height, "Chart height")->check(CLI::PositiveNumber);
    show->add_option("--last", show_opts->last, "Only show last N submissions/snapshots")
        ->check(CLI::NonNegativeNumber);
    show->callback([show_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const auto details = describe_session(cfg, show_opts->id);
        if (!details) {
            throw SessionError("Session not found: " + show_opts->id);
        }
        if (global_opts.json) {
            std::cout << session_details_to_json(*details, cfg).dump(2) << '\n';
            return;
        }
        const bool use_color = !global_opts.no_color && stdout_is_tty();
        print_session_show(
            *details,
            cfg,
            show_opts->segments,
            show_opts->ascii ? "ascii" : "",
            show_opts->width,
            show_opts->height,
            show_opts->last,
            use_color
        );
    });

    struct SyncOptions {
        std::string id;
        bool force = false;
    };
    auto sync_opts = std::make_shared<SyncOptions>();
    auto* sync = session->add_subcommand("sync", "Sync Codeforces submissions for a session");
    sync->fallthrough();
    sync->add_option("session-id", sync_opts->id, "Session ID")->required();
    sync->add_flag("--force", sync_opts->force, "Force refresh submissions from Codeforces");
    sync->callback([sync_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const auto count = sync_session_submissions(cfg, sync_opts->id, sync_opts->force);
        if (global_opts.json) {
            std::cout << nlohmann::json{
                {"session_id", sync_opts->id},
                {"submissions", count},
            }.dump(2) << '\n';
        } else {
            std::cout << "Synced " << count << " submission(s) for session "
                      << sync_opts->id << ".\n";
        }
    });

    struct SaveOptions {
        std::string id;
        std::string mode;
    };
    auto save_opts = std::make_shared<SaveOptions>();
    auto* save = session->add_subcommand("save", "Apply a retention mode to a session");
    save->fallthrough();
    save->add_option("session-id", save_opts->id, "Session ID")->required();
    save->add_option("--mode", save_opts->mode, "Retention mode: all, submissions, activity")
        ->required();
    save->callback([save_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const auto mode = parse_retention_mode(save_opts->mode);
        if (!mode || *mode == RetentionMode::Delete) {
            throw ConfigError(
                "Invalid retention mode '" + save_opts->mode +
                "'. Use all, submissions, or activity (use `session delete` to remove a session)"
            );
        }
        apply_session_retention(cfg, save_opts->id, *mode);
        if (global_opts.json) {
            std::cout << nlohmann::json{
                {"session_id", save_opts->id},
                {"mode", retention_mode_to_string(*mode)},
            }.dump(2) << '\n';
        } else {
            std::cout << "Saved session " << save_opts->id << " with mode "
                      << retention_mode_to_string(*mode) << ".\n";
        }
    });

    struct DeleteOptions {
        std::string id;
        std::string handle;
        bool force = false;
        bool all = false;
    };
    auto delete_opts = std::make_shared<DeleteOptions>();
    auto* remove = session->add_subcommand("delete", "Delete a session from history");
    remove->fallthrough();
    remove->add_option("session-id", delete_opts->id, "Session ID (optional with --all)");
    remove->add_option("-u,--handle", delete_opts->handle, "Codeforces handle (with --all)");
    remove->add_flag("--all", delete_opts->all, "Delete all sessions for the handle");
    remove->add_flag("--force", delete_opts->force, "Do not prompt for confirmation");
    remove->callback([delete_opts, &global_opts]() {
        if (delete_opts->all) {
            const std::string handle = resolve_handle(global_opts, delete_opts->handle);
            if (handle.empty()) {
                throw ConfigError("No Codeforces handle configured. Pass --handle or run `cfrc init`.");
            }
            const auto& cfg = global_opts.get_config();
            const auto sessions = list_sessions(cfg, handle, 100000);
            if (!delete_opts->force) {
                if (!stdin_is_tty()) {
                    throw SessionError("Refusing to delete all sessions without --force in non-interactive mode");
                }
                if (!confirm_prompt("Delete " + std::to_string(sessions.size()) +
                                    " session(s) for '" + handle + "'?")) {
                    std::cout << "Cancelled.\n";
                    return;
                }
            }
            for (const auto& session : sessions) {
                delete_session(session.id);
            }
            if (global_opts.json) {
                std::cout << nlohmann::json{
                    {"handle", handle},
                    {"deleted", sessions.size()},
                }.dump(2) << '\n';
            } else {
                std::cout << "Deleted " << sessions.size() << " session(s).\n";
            }
            return;
        }
        if (delete_opts->id.empty()) {
            throw ConfigError("Pass a session ID or --all");
        }
        const auto session = get_session(delete_opts->id);
        if (!session) {
            throw SessionError("Session not found: " + delete_opts->id);
        }
        if (!delete_opts->force) {
            if (!stdin_is_tty()) {
                throw SessionError("Refusing to delete without --force in non-interactive mode");
            }
            if (!confirm_prompt("Delete session " + delete_opts->id + "?")) {
                std::cout << "Cancelled.\n";
                return;
            }
        }
        delete_session(delete_opts->id);
        if (global_opts.json) {
            std::cout << nlohmann::json{
                {"id", delete_opts->id},
                {"deleted", true},
            }.dump(2) << '\n';
        } else {
            std::cout << "Deleted session " << delete_opts->id << ".\n";
        }
    });

    struct SnapshotsOptions {
        std::string id;
    };
    auto snapshots_opts = std::make_shared<SnapshotsOptions>();
    auto* snapshots = session->add_subcommand("snapshots", "List snapshots for a session");
    snapshots->fallthrough();
    snapshots->add_option("session-id", snapshots_opts->id, "Session ID")->required();
    snapshots->callback([snapshots_opts, &global_opts]() {
        const auto session = get_session(snapshots_opts->id);
        if (!session) {
            throw SessionError("Session not found: " + snapshots_opts->id);
        }
        const auto list = session_snapshots(snapshots_opts->id, false);
        if (global_opts.json) {
            nlohmann::json output = nlohmann::json::array();
            for (const auto& snapshot : list) {
                output.push_back({
                    {"id", snapshot.id},
                    {"ts", snapshot.ts},
                    {"trigger", snapshot_trigger_to_string(snapshot.trigger)},
                    {"label", snapshot.label},
                    {"hash", snapshot.hash},
                    {"size_bytes", snapshot.size_bytes},
                    {"lines", snapshot.lines},
                    {"has_content", snapshot.has_content},
                    {"submission_id", snapshot.submission_id
                        ? nlohmann::json(*snapshot.submission_id)
                        : nlohmann::json(nullptr)},
                });
            }
            std::cout << output.dump(2) << '\n';
            return;
        }
        if (list.empty()) {
            std::cout << "No snapshots for session " << snapshots_opts->id << ".\n";
            return;
        }
        std::cout << ui::pad_left("ID", 4) << "  "
                  << ui::pad_right("Time", 19) << "  "
                  << ui::pad_right("Trigger", 10) << "  "
                  << ui::pad_right("Label", 14) << "  "
                  << ui::pad_left("Lines", 7) << "  "
                  << ui::pad_left("Bytes", 9) << "  "
                  << ui::pad_right("State", 7) << "  Submission\n";
        for (const auto& snapshot : list) {
            std::cout << ui::pad_left(std::to_string(snapshot.id), 4) << "  "
                      << ui::pad_right(format_session_timestamp(snapshot.ts), 19) << "  "
                      << ui::pad_right(snapshot_trigger_to_string(snapshot.trigger), 10) << "  "
                      << ui::pad_right(ui::truncate_text(snapshot.label, 14), 14) << "  "
                      << ui::pad_left(std::to_string(snapshot.lines), 7) << "  "
                      << ui::pad_left(std::to_string(snapshot.size_bytes), 9) << "  "
                      << ui::pad_right(snapshot.has_content ? "stored" : "pruned", 7) << "  "
                      << (snapshot.submission_id ? std::to_string(*snapshot.submission_id) : "-")
                      << '\n';
        }
    });

    struct SnapshotOptions {
        std::string session_positional;
        std::string id_option;
        bool latest = false;
        std::string at;
        bool diff = false;
        std::string against;
    };
    auto snapshot_opts = std::make_shared<SnapshotOptions>();
    auto* snapshot = session->add_subcommand("snapshot",
        "Capture a manual snapshot or view/diff a stored snapshot");
    snapshot->fallthrough();
    snapshot->add_option("session-id", snapshot_opts->session_positional,
        "Session ID (optional for active manual snapshot)");
    snapshot->add_option("--id", snapshot_opts->id_option, "Session ID (alias)");
    snapshot->add_flag("--latest", snapshot_opts->latest, "View the latest snapshot");
    snapshot->add_option("--at", snapshot_opts->at, "Snapshot ID or timestamp to view");
    snapshot->add_flag("--diff", snapshot_opts->diff, "Show unified diff against previous snapshot");
    snapshot->add_option("--against", snapshot_opts->against,
        "Snapshot ID to diff against (with --diff)");
    snapshot->callback([snapshot_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        std::string session_id = snapshot_opts->session_positional;
        if (session_id.empty()) {
            session_id = snapshot_opts->id_option;
        }
        const bool view_mode =
            snapshot_opts->latest || !snapshot_opts->at.empty() || snapshot_opts->diff;
        if (session_id.empty()) {
            const std::string handle = resolve_handle(global_opts, "");
            if (handle.empty()) {
                throw ConfigError("No Codeforces handle configured. Pass a session ID or --handle.");
            }
            const auto active = describe_active_session(cfg, handle);
            if (!active) {
                throw SessionError("No active session found for '" + handle + "'");
            }
            session_id = active->session.id;
        }

        if (!view_mode) {
            const bool stored = snapshot_session(cfg, session_id);
            if (global_opts.json) {
                std::cout << nlohmann::json{{"session_id", session_id}, {"stored", stored}}.dump(2)
                          << '\n';
            } else if (stored) {
                std::cout << "Snapshot saved for session " << session_id << ".\n";
            } else {
                std::cout << "No file changes since the last snapshot; nothing stored.\n";
            }
            return;
        }

        const auto metadata = session_snapshots(session_id, false);
        if (metadata.empty()) {
            throw SessionError("No snapshots for session " + session_id);
        }
        auto select_snapshot = [&](const std::string& selector) -> std::optional<SessionSnapshot> {
            if (selector.empty()) {
                return metadata.back();
            }
            std::int64_t value = 0;
            try {
                std::size_t consumed = 0;
                value = std::stoll(selector, &consumed);
                if (consumed != selector.size()) {
                    throw std::invalid_argument("trailing");
                }
            } catch (...) {
                throw ConfigError("Invalid snapshot selector '" + selector + "'");
            }
            for (const auto& snapshot : metadata) {
                if (snapshot.id == value) {
                    return snapshot;
                }
            }
            const SessionSnapshot* closest = nullptr;
            std::int64_t best_diff = 0;
            for (const auto& snapshot : metadata) {
                if (snapshot.ts == value) {
                    return snapshot;
                }
                const std::int64_t diff = std::llabs(snapshot.ts - value);
                if (closest == nullptr || diff < best_diff) {
                    closest = &snapshot;
                    best_diff = diff;
                }
            }
            return closest != nullptr ? std::optional<SessionSnapshot>(*closest) : std::nullopt;
        };

        std::optional<SessionSnapshot> target_meta;
        if (snapshot_opts->latest) {
            target_meta = metadata.back();
        } else if (!snapshot_opts->at.empty()) {
            target_meta = select_snapshot(snapshot_opts->at);
        } else {
            target_meta = metadata.back();
        }
        if (!target_meta) {
            throw SessionError("Snapshot not found in session " + session_id);
        }
        const auto target = session_snapshot(target_meta->id, true);
        if (!target) {
            throw SessionError("Snapshot not found: " + std::to_string(target_meta->id));
        }

        if (snapshot_opts->diff) {
            std::optional<SessionSnapshot> base_meta;
            if (!snapshot_opts->against.empty()) {
                std::int64_t against_id = 0;
                try {
                    against_id = std::stoll(snapshot_opts->against);
                } catch (...) {
                    throw ConfigError("Invalid --against snapshot ID '" + snapshot_opts->against + "'");
                }
                for (const auto& snapshot : metadata) {
                    if (snapshot.id == against_id) {
                        base_meta = snapshot;
                        break;
                    }
                }
                if (!base_meta) {
                    throw SessionError("Snapshot not found: " + snapshot_opts->against);
                }
            } else {
                for (const auto& snapshot : metadata) {
                    if (snapshot.id == target->id) {
                        break;
                    }
                    if (snapshot.file_id == target->file_id) {
                        base_meta = snapshot;
                    }
                }
                if (!base_meta) {
                    throw SessionError("Snapshot " + std::to_string(target->id) +
                                       " has no previous snapshot for this file to diff against");
                }
            }
            const auto base = session_snapshot(base_meta->id, true);
            if (!base) {
                throw SessionError("Snapshot not found: " + std::to_string(base_meta->id));
            }
            if (!base->content) {
                throw SessionError(
                    "Snapshot " + std::to_string(base->id) +
                    " has no stored content (pruned by retention mode or exceeded size limit)"
                );
            }
            if (!target->content) {
                throw SessionError(
                    "Snapshot " + std::to_string(target->id) +
                    " has no stored content (pruned by retention mode or exceeded size limit)"
                );
            }
            const DiffStats stats = compute_diff_stats(*base->content, *target->content);
            std::ostringstream diff_out;
            diff_out << "--- snapshot " << base->id << " ("
                     << format_session_timestamp(base->ts) << ", "
                     << snapshot_trigger_to_string(base->trigger) << ")\n"
                     << "+++ snapshot " << target->id << " ("
                     << format_session_timestamp(target->ts) << ", "
                     << snapshot_trigger_to_string(target->trigger) << ")\n";
            if (stats.patch.empty()) {
                diff_out << "(no changes)\n";
            } else {
                diff_out << stats.patch;
                if (!stats.patch.empty() && stats.patch.back() != '\n') {
                    diff_out << '\n';
                }
            }
            if (global_opts.json) {
                nlohmann::json output;
                output["session_id"] = session_id;
                output["snapshot"] = {
                    {"id", target->id},
                    {"ts", target->ts},
                    {"trigger", snapshot_trigger_to_string(target->trigger)},
                    {"label", target->label},
                    {"lines", target->lines},
                    {"size_bytes", target->size_bytes},
                };
                output["against"] = base->id;
                output["diff"] = diff_out.str();
                output["added_lines"] = stats.added_lines;
                output["removed_lines"] = stats.removed_lines;
                std::cout << output.dump(2) << '\n';
            } else {
                std::cout << diff_out.str();
            }
            return;
        }

        if (!target->content) {
            throw SessionError(
                "Snapshot " + std::to_string(target->id) +
                " has no stored content (pruned by retention mode or exceeded size limit)"
            );
        }
        if (global_opts.json) {
            nlohmann::json output;
            output["session_id"] = session_id;
            output["id"] = target->id;
            output["ts"] = target->ts;
            output["trigger"] = snapshot_trigger_to_string(target->trigger);
            output["label"] = target->label;
            output["lines"] = target->lines;
            output["size_bytes"] = target->size_bytes;
            output["content"] = *target->content;
            std::cout << output.dump(2) << '\n';
        } else {
            std::cout << "Snapshot " << target->id << "  ·  "
                      << format_session_timestamp(target->ts) << "  ·  "
                      << snapshot_trigger_to_string(target->trigger);
            if (!target->label.empty()) {
                std::cout << "  ·  " << target->label;
            }
            std::cout << '\n';
            print_snapshot_content(*target);
        }
    });

    struct FreestyleOptions {
        std::string handle;
        std::string dir;
        std::string file;
        std::string ext;
        std::string label;
        bool recursive = false;
        bool dry_run = false;
        bool foreground = false;
    };
    auto freestyle_opts = std::make_shared<FreestyleOptions>();
    auto* freestyle = session->add_subcommand(
        "freestyle",
        "Watch a file/directory freestyle and detect/split problems later"
    );
    freestyle->fallthrough();
    freestyle->add_option("-u,--handle", freestyle_opts->handle, "Codeforces handle (defaults to config)");
    freestyle->add_option("--dir", freestyle_opts->dir, "Directory to watch (default: current directory)")
        ->type_name("DIR");
    freestyle->add_option("--file", freestyle_opts->file, "Single file to watch")->type_name("FILE");
    freestyle->add_option("--ext", freestyle_opts->ext, "Comma-separated extensions to include");
    freestyle->add_option("--label", freestyle_opts->label, "Optional session label");
    freestyle->add_flag("--recursive", freestyle_opts->recursive, "Scan subdirectories recursively");
    freestyle->add_flag("--dry-run", freestyle_opts->dry_run, "List files that would be tracked and exit");
    freestyle->add_flag("--foreground", freestyle_opts->foreground, "Run the watcher in the foreground");
    freestyle->callback([freestyle_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const std::string handle = resolve_handle(global_opts, freestyle_opts->handle);
        if (handle.empty()) {
            throw ConfigError("No Codeforces handle configured. Pass --handle or run `cfrc init`.");
        }
        if (!freestyle_opts->dir.empty() && !freestyle_opts->file.empty()) {
            throw ConfigError("Pass either --dir or --file for freestyle mode, not both");
        }
        FreestyleStartOptions options;
        options.single_file = !freestyle_opts->file.empty();
        options.path = options.single_file
            ? std::filesystem::path(freestyle_opts->file)
            : std::filesystem::path(freestyle_opts->dir.empty() ? "." : freestyle_opts->dir);
        options.recursive = freestyle_opts->recursive;
        options.label = freestyle_opts->label;
        options.extensions = split_comma_list(freestyle_opts->ext);
        options.dry_run = freestyle_opts->dry_run;

        if (freestyle_opts->dry_run) {
            const auto files = discover_freestyle_files(cfg, options);
            if (global_opts.json) {
                nlohmann::json output;
                output["count"] = files.size();
                output["files"] = nlohmann::json::array();
                for (const auto& file : files) {
                    output["files"].push_back(file.string());
                }
                std::cout << output.dump(2) << '\n';
            } else if (files.empty()) {
                std::cout << "No matching files found.\n";
            } else {
                for (const auto& file : files) {
                    std::cout << file.string() << '\n';
                }
            }
            return;
        }

        const Session session = start_freestyle_session(cfg, handle, options);
        if (freestyle_opts->foreground) {
            if (!global_opts.json) {
                std::cout << "Started freestyle session " << session.id
                          << " watching " << session.watch_root << '\n'
                          << "Watcher running in foreground; press Ctrl+C or run "
                          << "`cfrc session stop --handle " << handle << "` to stop.\n";
            }
            watch_session(cfg, session.id);
            const auto details = describe_session(cfg, session.id);
            if (global_opts.json) {
                if (details) {
                    std::cout << session_details_to_json(*details, cfg).dump(2) << '\n';
                }
            } else if (details) {
                std::cout << '\n';
                print_session_details(*details);
            }
            return;
        }
        bool launched_background = true;
        std::int64_t pid = 0;
        try {
            pid = spawn_background_watcher(session.id, global_opts.config_path);
        } catch (const std::exception& err) {
            launched_background = false;
            spdlog::warn(
                "Could not start background watcher ({}); falling back to foreground",
                err.what()
            );
        }
        if (launched_background) {
            if (global_opts.json) {
                const auto details = describe_session(cfg, session.id);
                if (details) {
                    std::cout << session_details_to_json(*details, cfg).dump(2) << '\n';
                }
            } else {
                std::cout << "Started freestyle session " << session.id << "  ·  watching "
                          << session.watch_root << "  ·  background\n"
                          << "Watching in background (pid " << pid
                          << "). Problems will be detected/split on stop; use "
                          << "`cfrc session split " << session.id << "` or "
                          << "`cfrc session segments " << session.id << "` to review.\n";
            }
            return;
        }
        if (!global_opts.json) {
            std::cout << "Started freestyle session " << session.id << "  ·  watching "
                      << session.watch_root << '\n'
                      << "Watcher running in foreground; press Ctrl+C or run "
                      << "`cfrc session stop --handle " << handle << "` to stop.\n";
        }
        watch_session(cfg, session.id);
        const auto details = describe_session(cfg, session.id);
        if (global_opts.json) {
            if (details) {
                std::cout << session_details_to_json(*details, cfg).dump(2) << '\n';
            }
        } else if (details) {
            std::cout << '\n';
            print_session_details(*details);
        }
    });

    struct SplitOptions {
        std::string id;
        bool auto_mode = false;
        bool interactive = false;
    };
    auto split_opts = std::make_shared<SplitOptions>();
    auto* split = session->add_subcommand(
        "split",
        "Run freestyle detection and propose/confirm problem segments"
    );
    split->fallthrough();
    split->add_option("session-id", split_opts->id, "Session ID")->required();
    split->add_flag("--auto", split_opts->auto_mode, "Apply automatic detection (default)");
    split->add_flag("--interactive", split_opts->interactive, "Confirm detected segments interactively");
    split->callback([split_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        if (split_opts->interactive && !stdin_is_tty()) {
            throw ConfigError("--interactive requires an interactive terminal");
        }
        auto result = split_freestyle_session(cfg, split_opts->id);
        if (split_opts->interactive) {
            for (const auto& segment : result.details.segments) {
                if (segment.confirmed) {
                    continue;
                }
                const std::string label = segment_problem_label(segment);
                if (confirm_prompt(
                        "Confirm segment #" + std::to_string(segment.id) + " (" + label +
                        ", " + segment.source + "/" + segment.confidence + ")?")) {
                    confirm_session_segment(cfg, split_opts->id, segment.id);
                }
            }
            if (const auto refreshed = describe_session(cfg, split_opts->id)) {
                result.details = *refreshed;
                result.proposed_segments = 0;
                for (const auto& segment : result.details.segments) {
                    if (!segment.confirmed) {
                        ++result.proposed_segments;
                    }
                }
            }
        }
        if (global_opts.json) {
            std::cout << session_details_to_json(result.details, cfg).dump(2) << '\n';
        } else {
            std::cout << "Session " << split_opts->id << "  ·  "
                      << result.details.segments.size() << " segment(s), "
                      << result.proposed_segments << " unconfirmed proposal(s)\n";
            print_segments_table(result.details, cfg);
            if (result.proposed_segments > 0) {
                std::cout << "Review with `cfrc session assign`, `cfrc session merge`, "
                          << "`cfrc session unassign`, or `cfrc session split --interactive`.\n";
            }
        }
    });

    struct SegmentsOptions {
        std::string id;
    };
    auto segments_opts = std::make_shared<SegmentsOptions>();
    auto* segments_cmd = session->add_subcommand("segments", "List segments for a session");
    segments_cmd->fallthrough();
    segments_cmd->add_option("session-id", segments_opts->id, "Session ID")->required();
    segments_cmd->callback([segments_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const auto details = describe_session(cfg, segments_opts->id);
        if (!details) {
            throw SessionError("Session not found: " + segments_opts->id);
        }
        if (global_opts.json) {
            const auto json = session_details_to_json(*details, cfg);
            std::cout << json["segments"].dump(2) << '\n';
        } else if (details->segments.empty()) {
            std::cout << "No segments for session " << segments_opts->id << ".\n";
        } else {
            print_segments_table(*details, cfg);
        }
    });

    struct AssignOptions {
        std::string id;
        std::string file;
        std::string problem;
        std::string label;
        std::string from;
        std::string to;
    };
    auto assign_opts = std::make_shared<AssignOptions>();
    auto* assign = session->add_subcommand(
        "assign",
        "Assign a tracked file or time range to a problem segment"
    );
    assign->fallthrough();
    assign->add_option("session-id", assign_opts->id, "Session ID")->required();
    assign->add_option("-f,--file", assign_opts->file, "Tracked file path")->required()->type_name("FILE");
    assign->add_option("--problem", assign_opts->problem, "Problem identifier like 1873E or 1873/E");
    assign->add_option("--label", assign_opts->label, "Freeform segment label if no problem is given");
    assign->add_option("--from", assign_opts->from, "Optional start timestamp (Unix seconds)");
    assign->add_option("--to", assign_opts->to, "Optional end timestamp (Unix seconds)");
    assign->callback([assign_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        std::optional<int> contest_id;
        std::string problem_index;
        if (!assign_opts->problem.empty()) {
            const auto problem = parse_problem_reference(assign_opts->problem);
            if (!problem) {
                throw ConfigError(
                    "Invalid problem identifier '" + assign_opts->problem +
                    "'. Expected format like 1873E or 1873/E"
                );
            }
            contest_id = problem->contest_id;
            problem_index = problem->index;
        } else if (assign_opts->label.empty()) {
            throw ConfigError("Pass --problem or --label for the assignment target");
        }
        std::optional<std::int64_t> from_ts;
        std::optional<std::int64_t> to_ts;
        if (!assign_opts->from.empty()) {
            from_ts = parse_timestamp_arg(assign_opts->from, "from");
        }
        if (!assign_opts->to.empty()) {
            to_ts = parse_timestamp_arg(assign_opts->to, "to");
        }
        if (from_ts && to_ts && *from_ts > *to_ts) {
            throw ConfigError("--from must be <= --to");
        }
        const auto segment = assign_session_file(
            cfg,
            assign_opts->id,
            assign_opts->file,
            contest_id,
            problem_index,
            assign_opts->label,
            from_ts,
            to_ts
        );
        if (global_opts.json) {
            std::cout << nlohmann::json{
                {"session_id", assign_opts->id},
                {"segment_id", segment.id},
                {"problem", segment_problem_label(segment)},
                {"confirmed", segment.confirmed},
            }.dump(2) << '\n';
        } else {
            std::cout << "Assigned " << assign_opts->file << " to segment #" << segment.id
                      << " (" << segment_problem_label(segment) << ") in session "
                      << assign_opts->id << ".\n";
        }
    });

    struct UnassignOptions {
        std::string id;
        std::string file;
        int segment = 0;
    };
    auto unassign_opts = std::make_shared<UnassignOptions>();
    auto* unassign = session->add_subcommand(
        "unassign",
        "Clear a file/segment assignment and return activity to the unassigned bucket"
    );
    unassign->fallthrough();
    unassign->add_option("session-id", unassign_opts->id, "Session ID")->required();
    unassign->add_option("-f,--file", unassign_opts->file, "Tracked file path");
    unassign->add_option("--segment", unassign_opts->segment, "Segment ID")
        ->check(CLI::NonNegativeNumber);
    unassign->callback([unassign_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        if (unassign_opts->file.empty() && unassign_opts->segment <= 0) {
            throw ConfigError("Pass --file or --segment to unassign");
        }
        std::optional<std::filesystem::path> file_path;
        if (!unassign_opts->file.empty()) {
            file_path = unassign_opts->file;
        }
        std::optional<int> segment_id;
        if (unassign_opts->segment > 0) {
            segment_id = unassign_opts->segment;
        }
        unassign_session_file(cfg, unassign_opts->id, file_path, segment_id);
        if (global_opts.json) {
            std::cout << nlohmann::json{
                {"session_id", unassign_opts->id},
                {"unassigned", true},
            }.dump(2) << '\n';
        } else {
            std::cout << "Unassigned activity in session " << unassign_opts->id << ".\n";
        }
    });

    struct MergeOptions {
        std::string id;
        std::string segments;
    };
    auto merge_opts = std::make_shared<MergeOptions>();
    auto* merge = session->add_subcommand("merge", "Merge multiple segments into the first one");
    merge->fallthrough();
    merge->add_option("session-id", merge_opts->id, "Session ID")->required();
    merge->add_option("--segments", merge_opts->segments, "Comma-separated segment IDs")->required();
    merge->callback([merge_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const auto ids = parse_segment_id_list(merge_opts->segments);
        const auto segment = merge_session_segments(cfg, merge_opts->id, ids);
        if (global_opts.json) {
            std::cout << nlohmann::json{
                {"session_id", merge_opts->id},
                {"segment_id", segment.id},
                {"problem", segment_problem_label(segment)},
            }.dump(2) << '\n';
        } else {
            std::cout << "Merged segments into #" << segment.id << " ("
                      << segment_problem_label(segment) << ") in session "
                      << merge_opts->id << ".\n";
        }
    });

    struct NoteOptions {
        std::string id;
        std::string text;
    };
    auto note_opts = std::make_shared<NoteOptions>();
    auto* note = session->add_subcommand("note", "Set a free-form note on a session");
    note->fallthrough();
    note->add_option("session-id", note_opts->id, "Session ID")->required();
    note->add_option("text", note_opts->text, "Note text")->required();
    note->callback([note_opts, &global_opts]() {
        set_session_note(note_opts->id, note_opts->text);
        if (global_opts.json) {
            std::cout << nlohmann::json{
                {"session_id", note_opts->id},
                {"note", note_opts->text},
            }.dump(2) << '\n';
        } else {
            std::cout << "Saved note for session " << note_opts->id << ".\n";
        }
    });

    struct FeedbackOptions {
        std::string id;
        std::string kind;
        int segment = 0;
    };
    auto feedback_opts = std::make_shared<FeedbackOptions>();
    auto* feedback = session->add_subcommand(
        "feedback",
        "Mark a session problem with recommendation feedback (skip/too_easy/too_hard/interested)"
    );
    feedback->fallthrough();
    feedback->add_option("session-id", feedback_opts->id, "Session ID")->required();
    feedback->add_option("kind", feedback_opts->kind,
        "Feedback: skip, too_easy, too_hard, interested")->required();
    feedback->add_option("--segment", feedback_opts->segment, "Optional segment ID")
        ->check(CLI::NonNegativeNumber);
    feedback->callback([feedback_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const auto details = describe_session(cfg, feedback_opts->id);
        if (!details) {
            throw SessionError("Session not found: " + feedback_opts->id);
        }
        const auto kind = parse_feedback_kind(feedback_opts->kind);
        if (!kind) {
            throw ConfigError(
                "Invalid feedback kind '" + feedback_opts->kind +
                "'. Use skip, too_easy, too_hard, or interested"
            );
        }
        const SessionSegment* selected = nullptr;
        for (const auto& segment : details->segments) {
            if (feedback_opts->segment > 0 && segment.id != feedback_opts->segment) {
                continue;
            }
            if (!segment.contest_id || segment.problem_index.empty()) {
                continue;
            }
            if (feedback_opts->segment > 0) {
                selected = &segment;
                break;
            }
            if (selected == nullptr) {
                selected = &segment;
            }
        }
        if (selected == nullptr) {
            throw SessionError("No problem segment found to attach feedback to");
        }
        submit_feedback(
            details->session.handle,
            *selected->contest_id,
            selected->problem_index,
            *kind
        );
        if (global_opts.json) {
            std::cout << nlohmann::json{
                {"session_id", feedback_opts->id},
                {"problem", segment_problem_label(*selected)},
                {"feedback", feedback_to_string(*kind)},
            }.dump(2) << '\n';
        } else {
            std::cout << "Recorded " << feedback_to_string(*kind) << " feedback for "
                      << segment_problem_label(*selected) << ".\n";
        }
    });

    struct ExportOptions {
        std::string id;
        std::string format = "md";
        std::string output;
    };
    auto export_opts = std::make_shared<ExportOptions>();
    auto* export_cmd = session->add_subcommand("export", "Export a session report as Markdown or JSON");
    export_cmd->fallthrough();
    export_cmd->add_option("session-id", export_opts->id, "Session ID")->required();
    export_cmd->add_option("--format", export_opts->format, "Export format: md or json")
        ->default_val("md");
    export_cmd->add_option("-o,--output", export_opts->output, "Write output to file")
        ->type_name("FILE");
    export_cmd->callback([export_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const auto details = describe_session(cfg, export_opts->id);
        if (!details) {
            throw SessionError("Session not found: " + export_opts->id);
        }
        const std::string format = normalize_tag(export_opts->format);
        std::string content;
        if (format == "md" || format == "markdown") {
            content = render_session_markdown(*details, cfg);
        } else if (format == "json") {
            content = session_details_to_json(*details, cfg).dump(2) + "\n";
        } else {
            throw ConfigError("Invalid export format '" + export_opts->format + "'. Use md or json");
        }
        if (!export_opts->output.empty()) {
            std::ofstream out(export_opts->output, std::ios::binary | std::ios::trunc);
            if (!out) {
                throw ConfigError("Cannot open export output file: " + export_opts->output);
            }
            out << content;
            if (!out) {
                throw ConfigError("Failed to write export output file: " + export_opts->output);
            }
            if (global_opts.json) {
                std::cout << nlohmann::json{
                    {"session_id", export_opts->id},
                    {"format", format},
                    {"output", export_opts->output},
                }.dump(2) << '\n';
            } else {
                std::cout << "Exported session " << export_opts->id << " to "
                          << export_opts->output << " (" << format << ").\n";
            }
        } else {
            std::cout << content;
        }
    });

    struct CompareOptions {
        std::string left;
        std::string right;
    };
    auto compare_opts = std::make_shared<CompareOptions>();
    auto* compare = session->add_subcommand("compare", "Compare two sessions");
    compare->fallthrough();
    compare->add_option("left-session-id", compare_opts->left, "First session ID")->required();
    compare->add_option("right-session-id", compare_opts->right, "Second session ID")->required();
    compare->callback([compare_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const auto left = describe_session(cfg, compare_opts->left);
        const auto right = describe_session(cfg, compare_opts->right);
        if (!left) {
            throw SessionError("Session not found: " + compare_opts->left);
        }
        if (!right) {
            throw SessionError("Session not found: " + compare_opts->right);
        }
        auto metrics_json = [](const SessionDetails& details) {
            nlohmann::json item;
            item["id"] = details.session.id;
            item["status"] = session_status_to_string(details.session.status);
            item["problems"] = nlohmann::json::array();
            for (const auto& segment : details.segments) {
                item["problems"].push_back(segment_problem_label(segment));
            }
            item["summary"] = summary_to_json(details.summary);
            item["submission_stats"] = {
                {"submission_count", details.submission_stats.submission_count},
                {"ok_count", details.submission_stats.ok_count},
                {"solved", details.submission_stats.solved},
                {"first_ok_offset_seconds", details.submission_stats.first_ok_offset_seconds
                    ? nlohmann::json(*details.submission_stats.first_ok_offset_seconds)
                    : nlohmann::json(nullptr)},
            };
            return item;
        };
        if (global_opts.json) {
            std::cout << nlohmann::json{
                {"left", metrics_json(*left)},
                {"right", metrics_json(*right)},
            }.dump(2) << '\n';
            return;
        }
        auto print_metric = [](const std::string& name, const std::string& l, const std::string& r) {
            std::cout << ui::pad_right(name, 16) << "\t"
                      << ui::pad_right(ui::truncate_text(l, 30), 30) << "\t"
                      << ui::pad_right(ui::truncate_text(r, 30), 30) << '\n';
        };
        std::cout << ui::pad_right("Metric", 16) << "\t"
                  << ui::pad_right(ui::truncate_text(left->session.id, 30), 30) << "\t"
                  << ui::pad_right(ui::truncate_text(right->session.id, 30), 30) << '\n';
        print_metric("Status",
            session_status_to_string(left->session.status),
            session_status_to_string(right->session.status));
        print_metric("Duration",
            format_duration(left->summary.duration_seconds),
            format_duration(right->summary.duration_seconds));
        print_metric("Active",
            format_duration(left->summary.active_seconds),
            format_duration(right->summary.active_seconds));
        print_metric("Edits",
            std::to_string(left->summary.edit_count),
            std::to_string(right->summary.edit_count));
        print_metric("Lines",
            "+" + std::to_string(left->summary.added_lines) + "/-" +
                std::to_string(left->summary.removed_lines),
            "+" + std::to_string(right->summary.added_lines) + "/-" +
                std::to_string(right->summary.removed_lines));
        print_metric("Snapshots",
            std::to_string(left->summary.snapshot_count),
            std::to_string(right->summary.snapshot_count));
        print_metric("Submissions",
            std::to_string(left->submission_stats.submission_count),
            std::to_string(right->submission_stats.submission_count));
        print_metric("Verdict",
            left->submission_stats.solved ? "solved" : "unsolved",
            right->submission_stats.solved ? "solved" : "unsolved");
        print_metric("First AC",
            left->submission_stats.first_ok_offset_seconds
                ? format_clock(*left->submission_stats.first_ok_offset_seconds)
                : "-",
            right->submission_stats.first_ok_offset_seconds
                ? format_clock(*right->submission_stats.first_ok_offset_seconds)
                : "-");
    });

    struct StorageOptions {
        std::string handle;
    };
    auto storage_opts = std::make_shared<StorageOptions>();
    auto* storage_cmd = session->add_subcommand("storage", "Show session and snapshot storage usage");
    storage_cmd->fallthrough();
    storage_cmd->add_option("-u,--handle", storage_opts->handle, "Codeforces handle (defaults to config)");
    storage_cmd->callback([storage_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const std::string handle = resolve_handle(global_opts, storage_opts->handle);
        if (handle.empty()) {
            throw ConfigError("No Codeforces handle configured. Pass --handle or run `cfrc init`.");
        }
        const auto sessions = list_sessions(cfg, handle, 100000);
        std::size_t snapshot_count = 0;
        std::size_t stored_count = 0;
        std::int64_t stored_bytes = 0;
        std::size_t active_count = 0;
        for (const auto& session : sessions) {
            if (session.status == SessionStatus::Active ||
                session.status == SessionStatus::Stopping) {
                ++active_count;
            }
            for (const auto& snapshot : session_snapshots(session.id, false)) {
                ++snapshot_count;
                if (snapshot.has_content) {
                    ++stored_count;
                    stored_bytes += snapshot.size_bytes;
                }
            }
        }
        if (global_opts.json) {
            std::cout << nlohmann::json{
                {"handle", handle},
                {"sessions", sessions.size()},
                {"active_sessions", active_count},
                {"snapshots", snapshot_count},
                {"stored_snapshots", stored_count},
                {"stored_bytes", stored_bytes},
            }.dump(2) << '\n';
        } else {
            std::cout << "Handle: " << handle << '\n'
                      << "Sessions: " << sessions.size()
                      << "  (active: " << active_count << ")\n"
                      << "Snapshots: " << snapshot_count
                      << "  (stored: " << stored_count << ", pruned: "
                      << (snapshot_count - stored_count) << ")\n"
                      << "Stored snapshot bytes: " << stored_bytes << '\n';
        }
    });

    struct PruneOptions {
        std::string handle;
        int older_than_days = 0;
        std::string mode;
        bool force = false;
    };
    auto prune_opts = std::make_shared<PruneOptions>();
    auto* prune = session->add_subcommand(
        "prune",
        "Apply a retention mode to sessions older than N days"
    );
    prune->fallthrough();
    prune->add_option("-u,--handle", prune_opts->handle, "Codeforces handle (defaults to config)");
    prune->add_option("--older-than", prune_opts->older_than_days, "Age threshold in days")
        ->required()->check(CLI::PositiveNumber);
    prune->add_option("--mode", prune_opts->mode, "Mode: submissions, activity, or delete")
        ->required();
    prune->add_flag("--force", prune_opts->force, "Do not prompt before pruning");
    prune->callback([prune_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const std::string handle = resolve_handle(global_opts, prune_opts->handle);
        if (handle.empty()) {
            throw ConfigError("No Codeforces handle configured. Pass --handle or run `cfrc init`.");
        }
        const auto mode = parse_retention_mode(prune_opts->mode);
        if (!mode || *mode == RetentionMode::All) {
            throw ConfigError(
                "Invalid prune mode '" + prune_opts->mode +
                "'. Use submissions, activity, or delete"
            );
        }
        const std::int64_t cutoff = unix_now() -
            static_cast<std::int64_t>(prune_opts->older_than_days) * 24 * 60 * 60;
        const auto sessions = list_sessions(cfg, handle, 100000);
        std::vector<Session> selected;
        for (const auto& session : sessions) {
            if (session.status != SessionStatus::Completed &&
                session.status != SessionStatus::Interrupted) {
                continue;
            }
            const std::int64_t age_ts = session.ended_at.value_or(session.started_at);
            if (age_ts < cutoff) {
                selected.push_back(session);
            }
        }
        if (selected.empty()) {
            if (global_opts.json) {
                std::cout << nlohmann::json{
                    {"handle", handle},
                    {"pruned", 0},
                    {"mode", retention_mode_to_string(*mode)},
                }.dump(2) << '\n';
            } else {
                std::cout << "No sessions older than " << prune_opts->older_than_days
                          << " day(s) to prune.\n";
            }
            return;
        }
        if (!prune_opts->force) {
            if (!stdin_is_tty()) {
                throw SessionError("Refusing to prune without --force in non-interactive mode");
            }
            if (!confirm_prompt(
                    "Apply retention mode '" + retention_mode_to_string(*mode) + "' to " +
                    std::to_string(selected.size()) + " old session(s)?")) {
                std::cout << "Cancelled.\n";
                return;
            }
        }
        for (const auto& session : selected) {
            apply_session_retention(cfg, session.id, *mode);
        }
        if (global_opts.json) {
            std::cout << nlohmann::json{
                {"handle", handle},
                {"pruned", selected.size()},
                {"mode", retention_mode_to_string(*mode)},
            }.dump(2) << '\n';
        } else {
            std::cout << "Pruned " << selected.size() << " session(s) with mode '"
                      << retention_mode_to_string(*mode) << "'.\n";
        }
    });

}

} // namespace cfrc
