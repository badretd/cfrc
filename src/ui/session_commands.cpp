// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/ui/commands.hpp"

#include "cfrc/domain/session.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/services/session_service.hpp"
#include "cfrc/ui/format.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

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

nlohmann::json session_details_to_json(const SessionDetails& details) {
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
    output["summary"] = {
        {"duration_seconds", details.summary.duration_seconds},
        {"active_seconds", details.summary.active_seconds},
        {"idle_seconds", details.summary.idle_seconds},
        {"edit_count", details.summary.edit_count},
        {"save_count", details.summary.save_count},
        {"snapshot_count", details.summary.snapshot_count},
        {"added_lines", details.summary.added_lines},
        {"removed_lines", details.summary.removed_lines},
        {"added_chars", details.summary.added_chars},
        {"removed_chars", details.summary.removed_chars},
        {"start_bytes", details.summary.start_bytes},
        {"end_bytes", details.summary.end_bytes},
        {"end_lines", details.summary.end_lines},
    };
    output["segments"] = nlohmann::json::array();
    for (const auto& segment : details.segments) {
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
    output["events"] = nlohmann::json::array();
    for (const auto& event : details.events) {
        output["events"].push_back({
            {"id", event.id},
            {"ts", event.ts},
            {"kind", session_event_kind_to_string(event.kind)},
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
            {"meta", event.meta},
        });
    }
    output["snapshots"] = nlohmann::json::array();
    for (const auto& snapshot : details.snapshots) {
        output["snapshots"].push_back({
            {"id", snapshot.id},
            {"ts", snapshot.ts},
            {"trigger", snapshot_trigger_to_string(snapshot.trigger)},
            {"label", snapshot.label},
            {"hash", snapshot.hash},
            {"size_bytes", snapshot.size_bytes},
            {"lines", snapshot.lines},
            {"has_content", snapshot.has_content || snapshot.content.has_value()},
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
        const auto& segment = details.segments.front();
        std::cout << "Problem: " << segment_problem_label(segment);
        if (!segment.problem_name.empty()) {
            std::cout << "  (" << segment.problem_name << ")";
        }
        if (segment.problem_rating) {
            std::cout << "  [" << *segment.problem_rating << "]";
        }
        std::cout << '\n';
    }
    if (!details.files.empty()) {
        const auto& file = details.files.front();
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
    std::cout << "Retention: " << retention_mode_to_string(session.retention) << '\n';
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

} // namespace

void setup_session_command(CLI::App& app, const GlobalOptions& global_opts) {
    auto* session = app.add_subcommand("session", "Track coding sessions and local file activity");
    session->fallthrough();
    session->require_subcommand(1);

    struct StartOptions {
        std::string handle;
        std::string problem;
        std::string file;
        std::string label;
        bool foreground = false;
    };
    auto start_opts = std::make_shared<StartOptions>();
    auto* start = session->add_subcommand("start", "Start tracking a session for a problem file");
    start->fallthrough();
    start->add_option("-u,--handle", start_opts->handle, "Codeforces handle (defaults to config)");
    start->add_option("problem", start_opts->problem, "Problem identifier like 1873E or 1873/E")
        ->required();
    start->add_option("-f,--file", start_opts->file, "Source file to watch")->required()->type_name("FILE");
    start->add_option("--label", start_opts->label, "Optional session label");
    start->add_flag("--foreground", start_opts->foreground, "Run the watcher in the foreground");
    start->callback([start_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const std::string handle = resolve_handle(global_opts, start_opts->handle);
        if (handle.empty()) {
            throw ConfigError("No Codeforces handle configured. Pass --handle or run `cfrc init`.");
        }
        const auto problem = parse_problem_reference(start_opts->problem);
        if (!problem) {
            throw ConfigError(
                "Invalid problem identifier '" + start_opts->problem +
                "'. Expected format like 1873E or 1873/E"
            );
        }

        SessionStartOptions options;
        options.contest_id = problem->contest_id;
        options.problem_index = problem->index;
        options.label = start_opts->label;
        options.file_path = start_opts->file;
        const Session session = start_session(cfg, handle, options);

        if (!global_opts.json) {
            std::cout << "Started session " << session.id << " for "
                      << problem->contest_id << problem->index << "  ·  watching "
                      << start_opts->file << '\n'
                      << "Watcher running in foreground; press Ctrl+C or run "
                      << "`cfrc session stop --handle " << handle << "` to stop.\n";
        }

        watch_session(cfg, session.id);

        const auto details = describe_session(cfg, session.id);
        if (global_opts.json) {
            if (details) {
                std::cout << session_details_to_json(*details).dump(2) << '\n';
            }
        } else if (details) {
            std::cout << '\n';
            print_session_details(*details);
        }
    });

    struct IdOptions {
        std::string handle;
        std::string id;
    };
    auto stop_opts = std::make_shared<IdOptions>();
    auto* stop = session->add_subcommand("stop", "Stop the active session and finalize it");
    stop->fallthrough();
    stop->add_option("-u,--handle", stop_opts->handle, "Codeforces handle (defaults to config)");
    stop->add_option("--id", stop_opts->id, "Session ID (defaults to active session)");
    stop->callback([stop_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        const std::string handle = resolve_handle(global_opts, stop_opts->handle);
        const Session stopped = stop_session(cfg, handle, stop_opts->id);
        const auto details = describe_session(cfg, stopped.id);
        if (global_opts.json) {
            if (details) {
                std::cout << session_details_to_json(*details).dump(2) << '\n';
            }
        } else if (details) {
            std::cout << "Stopped session " << stopped.id << '\n';
            print_session_details(*details);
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
                std::cout << session_details_to_json(*details).dump(2) << '\n';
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
        const auto sessions = list_sessions(handle, static_cast<std::size_t>(list_opts->limit));
        if (global_opts.json) {
            nlohmann::json output = nlohmann::json::array();
            for (const auto& session : sessions) {
                const auto details = describe_session(cfg, session.id);
                if (details) {
                    output.push_back(session_details_to_json(*details));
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

    auto snapshot_opts = std::make_shared<IdOptions>();
    auto* snapshot = session->add_subcommand("snapshot", "Capture a manual snapshot of the session file");
    snapshot->fallthrough();
    snapshot->add_option("-u,--handle", snapshot_opts->handle, "Codeforces handle (defaults to config)");
    snapshot->add_option("--id", snapshot_opts->id, "Session ID (defaults to active session)");
    snapshot->callback([snapshot_opts, &global_opts]() {
        const auto& cfg = global_opts.get_config();
        std::string session_id = snapshot_opts->id;
        if (session_id.empty()) {
            const std::string handle = resolve_handle(global_opts, snapshot_opts->handle);
            if (handle.empty()) {
                throw ConfigError("No Codeforces handle configured. Pass --handle or run `cfrc init`.");
            }
            const auto active = active_session(handle);
            if (!active) {
                throw SessionError("No active session found for '" + handle + "'");
            }
            session_id = active->id;
        }
        const bool stored = snapshot_session(cfg, session_id);
        if (global_opts.json) {
            std::cout << nlohmann::json{{"session_id", session_id}, {"stored", stored}}.dump(2)
                      << '\n';
        } else if (stored) {
            std::cout << "Snapshot saved for session " << session_id << ".\n";
        } else {
            std::cout << "No file changes since the last snapshot; nothing stored.\n";
        }
    });
}

} // namespace cfrc
