// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include "cfrc/app.hpp"
#include "cfrc/domain/session.hpp"
#include "cfrc/domain/session_detect.hpp"
#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/infra/database.hpp"
#include "cfrc/infra/file_watcher.hpp"
#include "cfrc/services/session_service.hpp"
#include "cfrc/ui/session_chart.hpp"
#include "helpers/test_env.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

using namespace cfrc_test;

namespace {

std::vector<char*> make_argv(std::vector<std::string>& args) {
    std::vector<char*> argv;
    argv.reserve(args.size());
    for (auto& arg : args) {
        argv.push_back(arg.data());
    }
    return argv;
}

std::string run_cli_json(const fs::path& config_path, std::vector<std::string> extra) {
    std::vector<std::string> args = {"cfrc", "-c", config_path.string(), "--json"};
    args.insert(args.end(), extra.begin(), extra.end());
    auto argv = make_argv(args);
    CoutCapture capture;
    REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    return capture.stream.str();
}

cfrc::Config make_session_config() {
    cfrc::Config cfg;
    cfg.handle = "tourist";
    cfg.rating = 1600;
    cfg.timezone = "UTC";
    cfg.api_url = "https://codeforces.com";
    cfg.session.poll_interval_ms = 20;
    cfg.session.snapshot_interval_minutes = 0;
    cfg.session.snapshot_on_save = true;
    cfg.session.max_snapshots = 50;
    cfg.session.auto_sync_on_stop = false;
    return cfg;
}

} // namespace

TEST_CASE("Session domain computes diff stats, hashes and parsing", "[session][domain]") {
    const auto insertion = cfrc::compute_diff_stats("a\nb\n", "a\nc\nb\n");
    REQUIRE(insertion.added_lines == 1);
    REQUIRE(insertion.removed_lines == 0);
    REQUIRE(insertion.added_chars == 1);
    REQUIRE(insertion.removed_chars == 0);
    REQUIRE(insertion.lines == 3);
    REQUIRE(insertion.bytes == 6);
    REQUIRE(insertion.patch.find("+c") != std::string::npos);

    const auto replacement = cfrc::compute_diff_stats("a\nb\n", "a\nx\ny\n");
    REQUIRE(replacement.removed_lines == 1);
    REQUIRE(replacement.added_lines == 2);
    REQUIRE(replacement.lines == 3);

    const auto deletion = cfrc::compute_diff_stats("a\nb\n", "a\n");
    REQUIRE(deletion.removed_lines == 1);
    REQUIRE(deletion.added_lines == 0);
    REQUIRE(deletion.lines == 1);

    REQUIRE(cfrc::count_lines("") == 0);
    REQUIRE(cfrc::count_lines("a") == 1);
    REQUIRE(cfrc::count_lines("a\nb") == 2);
    REQUIRE(cfrc::count_lines("a\nb\n") == 2);

    REQUIRE(cfrc::content_hash("abc") == cfrc::content_hash("abc"));
    REQUIRE(cfrc::content_hash("abc") != cfrc::content_hash("abd"));
    REQUIRE(cfrc::content_hash("abc").size() == 16);

    REQUIRE(cfrc::parse_problem_reference("1873E").has_value());
    REQUIRE(cfrc::parse_problem_reference("1873E")->contest_id == 1873);
    REQUIRE(cfrc::parse_problem_reference("1873E")->index == "E");
    REQUIRE(cfrc::parse_problem_reference("1873/e")->index == "E");
    REQUIRE_FALSE(cfrc::parse_problem_reference("abc").has_value());
    REQUIRE_FALSE(cfrc::parse_problem_reference("1873").has_value());

    REQUIRE(cfrc::detect_language("/tmp/main.cpp") == "cpp");
    REQUIRE(cfrc::detect_language("solution.py") == "python");
}

TEST_CASE("Session time accounting splits active and idle time", "[session][domain]") {
    using cfrc::compute_time_accounting;

    const auto empty = compute_time_accounting({}, 100, 200, 10);
    REQUIRE(empty.active_seconds == 0);
    REQUIRE(empty.idle_seconds == 100);

    const auto split = compute_time_accounting({105, 112, 150, 195}, 100, 200, 10);
    // 0-5 active, 5-12 active, 12-50 idle (38), 50-95 idle (45),
    // 95-100 active (5).
    REQUIRE(split.active_seconds == 17);
    REQUIRE(split.idle_seconds == 83);
    REQUIRE(split.active_seconds + split.idle_seconds == 100);

    const auto sorted = compute_time_accounting({195, 105}, 100, 200, 10);
    REQUIRE(sorted.active_seconds == 10);
    REQUIRE(sorted.idle_seconds == 90);
}

TEST_CASE("Session summary aggregates edit metrics", "[session][domain]") {
    cfrc::Session session;
    session.started_at = 100;
    session.ended_at = 160;

    std::vector<cfrc::SessionEvent> events;
    cfrc::SessionEvent start;
    start.kind = cfrc::SessionEventKind::SessionStart;
    start.ts = 100;
    events.push_back(start);

    cfrc::SessionEvent change1;
    change1.kind = cfrc::SessionEventKind::Change;
    change1.ts = 110;
    change1.added_lines = 4;
    change1.removed_lines = 1;
    change1.added_chars = 20;
    change1.removed_chars = 3;
    events.push_back(change1);

    cfrc::SessionEvent change2 = change1;
    change2.ts = 155;
    change2.added_lines = 2;
    change2.removed_lines = 0;
    change2.added_chars = 8;
    change2.removed_chars = 0;
    events.push_back(change2);

    std::vector<cfrc::SessionFile> files;
    cfrc::SessionFile file;
    file.start_bytes = 10;
    file.end_bytes = 50;
    file.end_lines = 9;
    files.push_back(file);

    const auto summary = cfrc::compute_session_summary(session, events, files, 3, 10);
    REQUIRE(summary.duration_seconds == 60);
    REQUIRE(summary.edit_count == 2);
    REQUIRE(summary.added_lines == 6);
    REQUIRE(summary.removed_lines == 1);
    REQUIRE(summary.added_chars == 28);
    REQUIRE(summary.removed_chars == 3);
    REQUIRE(summary.snapshot_count == 3);
    REQUIRE(summary.start_bytes == 10);
    REQUIRE(summary.end_bytes == 50);
    REQUIRE(summary.end_lines == 9);
    REQUIRE(summary.active_seconds + summary.idle_seconds == 60);
}

TEST_CASE("File watcher detects create, modify, delete and rejects binary files", "[session][watcher]") {
    TempDir dir;
    const auto path = dir.path / "main.cpp";
    const auto size_limit = 1024 * 1024;

    cfrc::PollingFileWatcher watcher(path, size_limit);
    REQUIRE_FALSE(watcher.current_state().exists);
    REQUIRE_FALSE(watcher.poll().has_value());

    write_file(path, "int main() {}\n");
    const auto created = watcher.poll();
    REQUIRE(created.has_value());
    REQUIRE(created->kind == cfrc::FileChangeKind::Created);
    REQUIRE(created->after.exists);
    REQUIRE(created->after.hash == cfrc::content_hash("int main() {}\n"));

    REQUIRE_FALSE(watcher.poll().has_value());

    write_file(path, "int main() { return 0; }\n");
    const auto modified = watcher.poll();
    REQUIRE(modified.has_value());
    REQUIRE(modified->kind == cfrc::FileChangeKind::Modified);
    REQUIRE(modified->before.content == "int main() {}\n");
    REQUIRE(modified->after.content == "int main() { return 0; }\n");

    fs::remove(path);
    const auto deleted = watcher.poll();
    REQUIRE(deleted.has_value());
    REQUIRE(deleted->kind == cfrc::FileChangeKind::Deleted);
    REQUIRE_FALSE(deleted->after.exists);

    const auto binary_path = dir.path / "binary.dat";
    write_file(binary_path, std::string("abc\0def", 7));
    REQUIRE_THROWS_AS(cfrc::read_file_state(binary_path, size_limit), cfrc::FileWatcherError);
}

TEST_CASE("Session service start, manual snapshot and cascade cleanup", "[session][service]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());

    const auto cfg = make_session_config();
    const auto file_path = dir.path / "main.cpp";
    write_file(file_path, "int main() {}\n");

    cfrc::SessionStartOptions options;
    options.contest_id = 1873;
    options.problem_index = "E";
    options.label = "test";
    options.file_path = file_path;

    const auto session = cfrc::start_session(cfg, "tourist", options);
    REQUIRE(!session.id.empty());
    REQUIRE(session.status == cfrc::SessionStatus::Active);
    REQUIRE(session.handle == "tourist");

    const auto details = cfrc::describe_session(cfg, session.id);
    REQUIRE(details.has_value());
    REQUIRE(details->segments.size() == 1);
    REQUIRE(details->segments[0].contest_id == 1873);
    REQUIRE(details->segments[0].problem_index == "E");
    REQUIRE(details->files.size() == 1);
    REQUIRE(details->files[0].path == fs::absolute(file_path).lexically_normal().string());
    REQUIRE(details->files[0].language == "cpp");
    REQUIRE(details->snapshots.size() == 1);
    REQUIRE(details->snapshots[0].trigger == cfrc::SnapshotTrigger::Start);
    REQUIRE(details->events.size() == 2); // start + snapshot

    REQUIRE_THROWS_AS(
        cfrc::start_session(cfg, "tourist", options),
        cfrc::SessionError
    );

    write_file(file_path, "int main() { return 0; }\n");
    REQUIRE(cfrc::snapshot_session(cfg, session.id, session.started_at + 5));
    REQUIRE_FALSE(cfrc::snapshot_session(cfg, session.id, session.started_at + 6));

    const auto snapshots = cfrc::describe_session(cfg, session.id);
    REQUIRE(snapshots->snapshots.size() == 2);
    REQUIRE(snapshots->snapshots[1].trigger == cfrc::SnapshotTrigger::Manual);

    cfrc::CacheDatabase database;
    database.delete_user_data("tourist");
    REQUIRE_FALSE(database.load_session(session.id).has_value());
}

TEST_CASE("Session CLI watches file changes and stops cleanly", "[session][cli]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());

    const auto cfg = make_session_config();
    const auto config_path = dir.path / "config.toml";
    cfrc::ConfigManager::save(cfg, config_path);

    const auto file_path = dir.path / "main.cpp";
    write_file(file_path, "int main() {}\n");

    cfrc::SessionStartOptions options;
    options.contest_id = 1873;
    options.problem_index = "E";
    options.file_path = file_path;
    const auto session = cfrc::start_session(cfg, "tourist", options);

    std::thread watcher_thread([&]() {
        cfrc::watch_session(cfg, session.id);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    write_file(file_path, "int main() {\n  return 0;\n}\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    write_file(file_path, "int main() {\n  int x = 1;\n  return x;\n}\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    const auto status_json = nlohmann::json::parse(run_cli_json(config_path, {"session", "status"}));
    REQUIRE(status_json["id"] == session.id);
    REQUIRE(status_json["status"] == "active");
    REQUIRE(status_json["summary"]["edit_count"].get<int>() >= 2);
    REQUIRE(status_json["summary"]["snapshot_count"].get<int>() >= 3);

    const auto stop_json = nlohmann::json::parse(run_cli_json(config_path, {"session", "stop"}));
    watcher_thread.join();
    REQUIRE(stop_json["id"] == session.id);
    REQUIRE(stop_json["status"] == "completed");
    REQUIRE(stop_json["ended_at"].is_number());
    REQUIRE(stop_json["events"].is_array());
    REQUIRE(stop_json["snapshots"].is_array());
    REQUIRE(stop_json["summary"]["snapshot_count"].get<int>() >= 3);
    REQUIRE(stop_json["summary"]["added_lines"].get<int>() > 0);

    const auto stopped_status = run_cli_json(config_path, {"session", "status"});
    REQUIRE(nlohmann::json::parse(stopped_status).is_null());

    const auto list_json = nlohmann::json::parse(run_cli_json(config_path, {"session", "list"}));
    REQUIRE(list_json.is_array());
    REQUIRE(list_json.size() == 1);
    REQUIRE(list_json[0]["id"] == session.id);
    REQUIRE(list_json[0]["status"] == "completed");

    const auto by_id = nlohmann::json::parse(
        run_cli_json(config_path, {"session", "status", "--id", session.id})
    );
    REQUIRE(by_id["id"] == session.id);
    REQUIRE(by_id["status"] == "completed");
}

TEST_CASE("Session timeline, segment summaries and chart rendering", "[session][domain]") {
    cfrc::Session session;
    session.id = "s-test";
    session.handle = "tourist";
    session.started_at = 100;
    session.ended_at = 200;

    cfrc::SessionSegment segment;
    segment.id = 1;
    segment.session_id = session.id;
    segment.contest_id = 1873;
    segment.problem_index = "E";
    segment.started_at = 100;
    segment.ended_at = 160;

    cfrc::SessionFile file;
    file.id = 1;
    file.session_id = session.id;
    file.segment_id = 1;
    file.path = "/tmp/main.cpp";
    file.first_seen = 100;
    file.last_seen = 160;
    file.start_bytes = 10;
    file.end_bytes = 50;
    file.end_lines = 4;

    std::vector<cfrc::SessionEvent> events;
    cfrc::SessionEvent change;
    change.id = 1;
    change.session_id = session.id;
    change.segment_id = 1;
    change.file_id = 1;
    change.ts = 110;
    change.kind = cfrc::SessionEventKind::Change;
    change.added_lines = 4;
    change.removed_lines = 1;
    change.added_chars = 20;
    change.removed_chars = 3;
    events.push_back(change);
    change.id = 2;
    change.ts = 160;
    change.added_lines = 2;
    change.removed_lines = 0;
    change.added_chars = 8;
    change.removed_chars = 0;
    events.push_back(change);

    const auto seg_summary =
        cfrc::compute_segment_summary(segment, events, {file}, 2, 25);
    REQUIRE(seg_summary.duration_seconds == 60);
    REQUIRE(seg_summary.edit_count == 2);
    REQUIRE(seg_summary.added_lines == 6);
    REQUIRE(seg_summary.removed_lines == 1);
    REQUIRE(seg_summary.start_bytes == 10);
    REQUIRE(seg_summary.end_bytes == 50);
    REQUIRE(seg_summary.active_seconds + seg_summary.idle_seconds == 60);

    std::vector<cfrc::SessionSubmission> submissions = {
        {session.id, 501, 1, "WRONG_ANSWER", 120, "sync"},
        {session.id, 502, 1, "OK", 140, "sync"},
    };
    const auto stats = cfrc::compute_submission_stats(session, submissions);
    REQUIRE(stats.submission_count == 2);
    REQUIRE(stats.ok_count == 1);
    REQUIRE(stats.solved);
    REQUIRE(stats.first_submission_offset_seconds == 20);
    REQUIRE(stats.last_submission_offset_seconds == 40);
    REQUIRE(stats.first_ok_offset_seconds == 40);

    std::vector<cfrc::SessionSnapshot> snapshots;
    cfrc::SessionSnapshot snapshot;
    snapshot.id = 1;
    snapshot.session_id = session.id;
    snapshot.segment_id = 1;
    snapshot.file_id = 1;
    snapshot.ts = 150;
    snapshot.trigger = cfrc::SnapshotTrigger::Save;
    snapshots.push_back(snapshot);

    const auto timeline = cfrc::build_session_timeline(
        session,
        events,
        submissions,
        snapshots,
        10,
        25
    );
    REQUIRE(timeline.started_at == 100);
    REQUIRE(timeline.ended_at == 200);
    REQUIRE(timeline.bucket_seconds == 10);
    REQUIRE(timeline.buckets.size() == 10);
    REQUIRE(timeline.buckets[1].edits == 1);
    REQUIRE(timeline.buckets[6].edits == 1);
    REQUIRE(timeline.submissions.size() == 2);
    REQUIRE(timeline.submissions[0].label == "WRONG_ANSWER");
    REQUIRE(timeline.submissions[1].label == "OK");
    REQUIRE(timeline.snapshots.size() == 1);
    REQUIRE(timeline.idle_spans.size() == 2);

    cfrc::SessionChartOptions chart_options;
    chart_options.width = 60;
    chart_options.height = 3;
    chart_options.ascii = true;
    const auto ascii_lines = cfrc::render_session_timeline(timeline, chart_options);
    REQUIRE(ascii_lines.size() >= 5);
    REQUIRE(ascii_lines[0].find('|') != std::string::npos);
    bool has_bar = false;
    for (const auto& line : ascii_lines) {
        if (line.find('#') != std::string::npos) {
            has_bar = true;
        }
    }
    REQUIRE(has_bar);
    chart_options.ascii = false;
    const auto unicode_lines = cfrc::render_session_timeline(timeline, chart_options);
    REQUIRE_FALSE(unicode_lines.empty());
}

TEST_CASE("Multi-problem session groups files, tracks both, and adds mappings", "[session][multi]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());
    const auto cfg = make_session_config();

    const auto e_path = dir.path / "e.cpp";
    const auto header_path = dir.path / "hdr.hpp";
    const auto b_path = dir.path / "b.py";
    const auto c_path = dir.path / "c.py";
    write_file(e_path, "int main() {}\n");
    write_file(header_path, "#pragma once\n");
    write_file(b_path, "print(1)\n");
    write_file(c_path, "print(2)\n");

    cfrc::SessionStartOptions options;
    cfrc::SessionMappingOptions map_e;
    map_e.contest_id = 1873;
    map_e.problem_index = "E";
    map_e.files = {e_path};
    cfrc::SessionMappingOptions map_b;
    map_b.contest_id = 1874;
    map_b.problem_index = "B";
    map_b.files = {b_path};
    options.mappings = {map_e, map_b};

    const auto session = cfrc::start_session(cfg, "tourist", options);
    REQUIRE(session.mode == cfrc::SessionMode::Multi);
    auto details = cfrc::describe_session(cfg, session.id);
    REQUIRE(details.has_value());
    REQUIRE(details->segments.size() == 2);
    REQUIRE(details->files.size() == 2);
    REQUIRE(details->snapshots.size() == 2);
    REQUIRE(details->files[0].start_bytes > 0);
    REQUIRE_FALSE(details->files[0].initial_hash.empty());
    REQUIRE(details->snapshots[0].segment_id == details->segments[0].id);
    REQUIRE(details->snapshots[1].segment_id == details->segments[1].id);

    // Attach another file to the same problem segment, then a new problem segment.
    cfrc::SessionMappingOptions add_same;
    add_same.contest_id = 1873;
    add_same.problem_index = "E";
    add_same.files = {header_path};
    const auto same_segment = cfrc::add_session_mapping(cfg, session.id, add_same);
    REQUIRE(same_segment.id == details->segments[0].id);
    cfrc::SessionMappingOptions add_new;
    add_new.contest_id = 1875;
    add_new.problem_index = "C";
    add_new.files = {c_path};
    const auto new_segment = cfrc::add_session_mapping(cfg, session.id, add_new);
    REQUIRE(new_segment.id != same_segment.id);

    std::thread watcher_thread([&]() { cfrc::watch_session(cfg, session.id); });
    std::this_thread::sleep_for(std::chrono::milliseconds(180));
    write_file(e_path, "int main() { return 1; }\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    write_file(b_path, "print(100)\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(180));
    const auto stopped = cfrc::stop_session(cfg, "tourist", "", std::nullopt, false);
    watcher_thread.join();
    REQUIRE(stopped.status == cfrc::SessionStatus::Completed);

    details = cfrc::describe_session(cfg, session.id);
    REQUIRE(details.has_value());
    REQUIRE(details->segments.size() == 3);
    REQUIRE(details->files.size() == 4);
    REQUIRE(details->session.mode == cfrc::SessionMode::Multi);
    const auto seg_e = cfrc::compute_segment_summary(
        details->segments[0], details->events, details->files, 0,
        cfg.session.idle_threshold_seconds
    );
    REQUIRE(seg_e.edit_count >= 1);
    const auto seg_b = cfrc::compute_segment_summary(
        details->segments[1], details->events, details->files, 0,
        cfg.session.idle_threshold_seconds
    );
    REQUIRE(seg_b.edit_count >= 1);
    const auto seg_c = cfrc::compute_segment_summary(
        details->segments[2], details->events, details->files, 0,
        cfg.session.idle_threshold_seconds
    );
    REQUIRE(seg_c.edit_count == 0);
}

TEST_CASE("Stale active sessions are recovered as interrupted", "[session][recovery]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());
    auto cfg = make_session_config();
    cfg.session.watcher_timeout_seconds = 5;

    const auto file_path = dir.path / "main.cpp";
    write_file(file_path, "int main() {}\n");
    cfrc::SessionStartOptions options;
    options.contest_id = 1873;
    options.problem_index = "E";
    options.file_path = file_path;
    const auto session = cfrc::start_session(cfg, "tourist", options);

    cfrc::CacheDatabase database;
    database.update_session_watcher(session.id, 999999, cfrc::unix_now() - 100);

    const auto active = cfrc::describe_active_session(cfg, "tourist");
    REQUIRE_FALSE(active.has_value());
    const auto recovered = cfrc::describe_session(cfg, session.id);
    REQUIRE(recovered.has_value());
    REQUIRE(recovered->session.status == cfrc::SessionStatus::Interrupted);
    REQUIRE(recovered->session.ended_at.has_value());
    REQUIRE(recovered->summary.snapshot_count >= 1);
}

TEST_CASE("Session sync, timeline show, snapshot viewer and diffs", "[session][sync][cli]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());
    const auto cfg = make_session_config();
    const auto config_path = dir.path / "config.toml";
    cfrc::ConfigManager::save(cfg, config_path);

    const auto file_path = dir.path / "main.cpp";
    write_file(file_path, "v0\n");
    cfrc::SessionStartOptions options;
    options.contest_id = 1873;
    options.problem_index = "E";
    options.file_path = file_path;
    const auto session = cfrc::start_session(cfg, "tourist", options);
    const auto t = session.started_at;

    write_file(file_path, "v1\n");
    REQUIRE(cfrc::snapshot_session(cfg, session.id, t + 5));
    write_file(file_path, "v2\n");
    REQUIRE(cfrc::snapshot_session(cfg, session.id, t + 10));
    write_file(file_path, "v3\n");
    REQUIRE(cfrc::snapshot_session(cfg, session.id, t + 20));

    std::thread watcher_thread([&]() { cfrc::watch_session(cfg, session.id); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    cfrc::stop_session(cfg, "tourist", "", std::nullopt, false);
    watcher_thread.join();

    cfrc::CacheDatabase database;
    database.replace_submissions(
        "tourist",
        {
            {501, 1873, "E", "WRONG_ANSWER", t + 4},
            {502, 1873, "E", "OK", t + 8},
        },
        cfg.api_url,
        cfrc::unix_now()
    );

    const auto sync_json = nlohmann::json::parse(
        run_cli_json(config_path, {"session", "sync", session.id})
    );
    REQUIRE(sync_json["session_id"] == session.id);
    REQUIRE(sync_json["submissions"] == 2);

    const auto details = cfrc::describe_session(cfg, session.id);
    REQUIRE(details.has_value());
    REQUIRE(details->submissions.size() == 2);
    REQUIRE(details->submission_stats.solved);
    REQUIRE(details->submission_stats.ok_count == 1);
    REQUIRE(details->segments[0].status == "solved");

    const auto show_json = nlohmann::json::parse(
        run_cli_json(config_path, {"session", "show", session.id})
    );
    REQUIRE(show_json["id"] == session.id);
    REQUIRE(show_json["submissions"].size() == 2);
    REQUIRE(show_json["timeline"]["buckets"].is_array());
    REQUIRE(show_json["timeline"]["submissions"].size() == 2);
    REQUIRE(show_json["segments"][0]["summary"]["edit_count"].get<int>() >= 0);

    std::string show_text;
    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "session", "show", session.id,
            "--ascii", "--width", "60", "--segments"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        show_text = capture.stream.str();
    }
    REQUIRE(show_text.find("Activity") != std::string::npos);
    REQUIRE(show_text.find("Submissions") != std::string::npos);
    REQUIRE(show_text.find("WRONG_ANSWER") != std::string::npos);
    REQUIRE(show_text.find("Snapshots") != std::string::npos);

    const auto latest_json = nlohmann::json::parse(
        run_cli_json(config_path, {"session", "snapshot", session.id, "--latest"})
    );
    REQUIRE(latest_json["id"] == details->snapshots.back().id);
    REQUIRE(latest_json["content"] == "v3\n");

    const auto diff_json = nlohmann::json::parse(
        run_cli_json(config_path, {"session", "snapshot", session.id, "--latest", "--diff"})
    );
    REQUIRE(diff_json["against"] == details->snapshots[details->snapshots.size() - 2].id);
    REQUIRE(diff_json["added_lines"] == 1);
    REQUIRE(diff_json["removed_lines"] == 1);
    const std::string diff_text = diff_json["diff"];
    REQUIRE(diff_text.find("-v2") != std::string::npos);
    REQUIRE(diff_text.find("+v3") != std::string::npos);

    const auto first_snapshots = cfrc::session_snapshots(session.id, true);
    REQUIRE_FALSE(first_snapshots.empty());
    const auto at_json = nlohmann::json::parse(
        run_cli_json(config_path, {
            "session", "snapshot", session.id,
            "--at", std::to_string(first_snapshots[1].id)
        })
    );
    REQUIRE(at_json["content"] == "v1\n");
}

TEST_CASE("Session retention modes prune snapshot content and delete sessions", "[session][retention][cli]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());
    const auto cfg = make_session_config();
    const auto config_path = dir.path / "config.toml";
    cfrc::ConfigManager::save(cfg, config_path);

    const auto file_path = dir.path / "main.cpp";
    write_file(file_path, "v0\n");
    cfrc::SessionStartOptions options;
    options.contest_id = 1873;
    options.problem_index = "E";
    options.file_path = file_path;
    const auto session = cfrc::start_session(cfg, "tourist", options);
    const auto t = session.started_at;
    write_file(file_path, "v1\n");
    REQUIRE(cfrc::snapshot_session(cfg, session.id, t + 5));
    write_file(file_path, "v2\n");
    REQUIRE(cfrc::snapshot_session(cfg, session.id, t + 10));
    write_file(file_path, "v3\n");
    REQUIRE(cfrc::snapshot_session(cfg, session.id, t + 20));

    std::thread watcher_thread([&]() { cfrc::watch_session(cfg, session.id); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    cfrc::stop_session(cfg, "tourist", "", std::nullopt, false);
    watcher_thread.join();

    cfrc::CacheDatabase database;
    database.replace_submissions(
        "tourist",
        {
            {501, 1873, "E", "WRONG_ANSWER", t + 4},
            {502, 1873, "E", "OK", t + 8},
        },
        cfg.api_url,
        cfrc::unix_now()
    );
    cfrc::sync_session_submissions(cfg, session.id, false);

    auto before = cfrc::session_snapshots(session.id, false);
    REQUIRE(before.size() == 4);
    REQUIRE(before.back().has_content);

    const auto save_sub_json = nlohmann::json::parse(
        run_cli_json(config_path, {"session", "save", session.id, "--mode", "submissions"})
    );
    REQUIRE(save_sub_json["mode"] == "submissions");
    auto after_sub = cfrc::session_snapshots(session.id, false);
    REQUIRE(after_sub.front().has_content);
    REQUIRE(after_sub[1].has_content);
    REQUIRE(after_sub[2].has_content);
    REQUIRE_FALSE(after_sub.back().has_content);

    run_cli_json(config_path, {"session", "save", session.id, "--mode", "activity"});
    auto after_activity = cfrc::session_snapshots(session.id, false);
    for (const auto& snapshot : after_activity) {
        REQUIRE_FALSE(snapshot.has_content);
    }

    // Upgrading back to `all` does not restore pruned content.
    run_cli_json(config_path, {"session", "save", session.id, "--mode", "all"});
    auto after_all = cfrc::session_snapshots(session.id, false);
    for (const auto& snapshot : after_all) {
        REQUIRE_FALSE(snapshot.has_content);
    }
    REQUIRE(cfrc::get_session(session.id)->retention == cfrc::RetentionMode::All);

    const auto delete_json = nlohmann::json::parse(
        run_cli_json(config_path, {"session", "delete", session.id, "--force"})
    );
    REQUIRE(delete_json["deleted"] == true);
    REQUIRE_FALSE(cfrc::get_session(session.id).has_value());
}

#ifndef _WIN32
TEST_CASE("Background spawn records watcher pid and CLI multi syntax parses", "[session][cli][background]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());
    const auto cfg = make_session_config();
    const auto config_path = dir.path / "config.toml";
    cfrc::ConfigManager::save(cfg, config_path);

    const auto e_path = dir.path / "e.cpp";
    const auto b_path = dir.path / "b.cpp";
    write_file(e_path, "int main() {}\n");
    write_file(b_path, "int main() {}\n");

    const auto script_path = dir.path / "fake-watcher.sh";
    write_file(script_path, "#!/bin/sh\nexit 0\n");
    fs::permissions(
        script_path,
        fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
            fs::perms::others_read | fs::perms::others_exec
    );
    ScopedEnv exe_env("CFRC_EXE_PATH", script_path.string().c_str());

    const auto map_json = nlohmann::json::parse(run_cli_json(config_path, {
        "session", "start",
        "--map", "1873E=" + e_path.string(),
        "--map", "1874B=" + b_path.string()
    }));
    REQUIRE(map_json["id"].is_string());
    REQUIRE(map_json["mode"] == "multi");
    REQUIRE(map_json["segments"].size() == 2);
    const std::string map_session_id = map_json["id"];
    const auto stored = cfrc::get_session(map_session_id);
    REQUIRE(stored.has_value());
    REQUIRE(stored->watcher_pid > 0);
    REQUIRE(stored->watcher_pid != static_cast<std::int64_t>(getpid()));

    run_cli_json(config_path, {"session", "delete", map_session_id, "--force"});

    const auto pair_json = nlohmann::json::parse(run_cli_json(config_path, {
        "session", "start",
        "1873E=" + e_path.string(),
        "1874B=" + b_path.string()
    }));
    REQUIRE(pair_json["mode"] == "multi");
    REQUIRE(pair_json["segments"].size() == 2);
    run_cli_json(config_path, {"session", "delete", pair_json["id"], "--force"});

    const auto resolve_dir = dir.path / "resolve";
    fs::create_directories(resolve_dir);
    write_file(resolve_dir / "1873E.cpp", "int main() {}\n");
    write_file(resolve_dir / "1874B.py", "print(1)\n");
    const auto dir_json = nlohmann::json::parse(run_cli_json(config_path, {
        "session", "start", "1873E", "1874B", "--dir", resolve_dir.string()
    }));
    REQUIRE(dir_json["mode"] == "multi");
    REQUIRE(dir_json["segments"].size() == 2);
    run_cli_json(config_path, {"session", "delete", dir_json["id"], "--force"});
}
#endif

TEST_CASE("One shared file supports multiple problem segments via add/switch", "[session][shared-file][sync]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());
    const auto cfg = make_session_config();

    const auto scratch = dir.path / "scratch.cpp";
    write_file(scratch, "// start\n");

    cfrc::SessionStartOptions start_options;
    start_options.contest_id = 1873;
    start_options.problem_index = "E";
    start_options.file_path = scratch;
    const auto session = cfrc::start_session(cfg, "tourist", start_options);
    const auto t = session.started_at;

    // Adding the same file for another problem switches the file's active segment.
    cfrc::SessionMappingOptions mapping_b;
    mapping_b.contest_id = 1874;
    mapping_b.problem_index = "B";
    mapping_b.files = {scratch};
    const auto seg_b = cfrc::add_session_mapping(cfg, session.id, mapping_b);
    auto details = cfrc::describe_session(cfg, session.id);
    REQUIRE(details.has_value());
    REQUIRE(details->session.mode == cfrc::SessionMode::Multi);
    REQUIRE(details->segments.size() == 2);
    REQUIRE(details->files.size() == 1);
    REQUIRE(details->files[0].segment_id == seg_b.id);

    const auto seg_a = cfrc::switch_session_segment(
        cfg, session.id, 1873, "E", "", scratch
    );
    details = cfrc::describe_session(cfg, session.id);
    REQUIRE(details->files[0].segment_id == seg_a.id);

    std::thread watcher_thread([&]() { cfrc::watch_session(cfg, session.id); });
    std::this_thread::sleep_for(std::chrono::milliseconds(180));
    write_file(scratch, "// solution A\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    cfrc::switch_session_segment(cfg, session.id, 1874, "B", "", scratch);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    write_file(scratch, "// solution B\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(180));
    cfrc::stop_session(cfg, "tourist", "", std::nullopt, false);
    watcher_thread.join();

    details = cfrc::describe_session(cfg, session.id);
    REQUIRE(details.has_value());
    REQUIRE(details->files.size() == 1);
    for (const auto& segment : details->segments) {
        const auto summary = cfrc::compute_segment_summary(
            segment, details->events, details->files, 0,
            cfg.session.idle_threshold_seconds
        );
        REQUIRE(summary.edit_count >= 1);
    }
    bool has_a_snapshot = false;
    bool has_b_snapshot = false;
    for (const auto& snapshot : details->snapshots) {
        if (snapshot.segment_id == seg_a.id) {
            has_a_snapshot = true;
        }
        if (snapshot.segment_id == seg_b.id) {
            has_b_snapshot = true;
        }
    }
    REQUIRE(has_a_snapshot);
    REQUIRE(has_b_snapshot);

    cfrc::CacheDatabase database;
    database.replace_submissions(
        "tourist",
        {
            {501, 1873, "E", "OK", t + 4},
            {502, 1874, "B", "WRONG_ANSWER", t + 8},
        },
        cfg.api_url,
        cfrc::unix_now()
    );
    cfrc::sync_session_submissions(cfg, session.id, false);
    details = cfrc::describe_session(cfg, session.id);
    REQUIRE(details->submissions.size() == 2);
    bool linked_a = false;
    bool linked_b = false;
    for (const auto& submission : details->submissions) {
        if (submission.submission_id == 501 && submission.segment_id == seg_a.id) {
            linked_a = true;
        }
        if (submission.submission_id == 502 && submission.segment_id == seg_b.id) {
            linked_b = true;
        }
    }
    REQUIRE(linked_a);
    REQUIRE(linked_b);
    REQUIRE(details->segments[0].status == "solved");
    REQUIRE(details->segments[1].status == "unsolved");
}

TEST_CASE("cfrc sync links cached submissions to existing sessions", "[session][sync][cli]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());
    const auto cfg = make_session_config();
    const auto config_path = dir.path / "config.toml";
    cfrc::ConfigManager::save(cfg, config_path);

    const auto file_path = dir.path / "main.cpp";
    write_file(file_path, "int main() {}\n");
    cfrc::SessionStartOptions options;
    options.contest_id = 1873;
    options.problem_index = "E";
    options.file_path = file_path;
    const auto session = cfrc::start_session(cfg, "tourist", options);

    std::thread watcher_thread([&]() { cfrc::watch_session(cfg, session.id); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    cfrc::stop_session(cfg, "tourist", "", std::nullopt, false);
    watcher_thread.join();

    cfrc::CacheDatabase database;
    const auto now = cfrc::unix_now();
    database.replace_problems({}, cfg.api_url, now);
    database.replace_submissions(
        "tourist",
        {{601, 1873, "E", "OK", session.started_at}},
        cfg.api_url,
        now
    );

    const auto first_sync = nlohmann::json::parse(run_cli_json(config_path, {"sync"}));
    REQUIRE(first_sync["sessions"]["updated"] == 1);
    REQUIRE(first_sync["sessions"]["submissions"] == 1);

    const auto details = cfrc::describe_session(cfg, session.id);
    REQUIRE(details.has_value());
    REQUIRE(details->submissions.size() == 1);
    REQUIRE(details->submissions[0].submission_id == 601);
    REQUIRE(details->segments[0].status == "solved");

    const auto second_sync = nlohmann::json::parse(run_cli_json(config_path, {"sync"}));
    REQUIRE(second_sync["sessions"]["updated"] == 0);
    REQUIRE(second_sync["sessions"]["submissions"] == 1);
}

TEST_CASE("Freestyle detection helpers recognize headers, filenames and scratchpads", "[session][freestyle][detect]") {
    const auto url = cfrc::detect_problem_from_header(
        "// https://codeforces.com/contest/1873/problem/E\nint main(){}\n"
    );
    REQUIRE(url.has_value());
    REQUIRE(url->problem.contest_id == 1873);
    REQUIRE(url->problem.index == "E");
    REQUIRE(url->source == "url");
    REQUIRE(url->confidence == "high");

    const auto problemset_url = cfrc::detect_problem_from_header(
        "# see https://codeforces.com/problemset/problem/1874/B\n"
    );
    REQUIRE(problemset_url.has_value());
    REQUIRE(problemset_url->problem.contest_id == 1874);
    REQUIRE(problemset_url->problem.index == "B");

    const auto cf_comment = cfrc::detect_problem_from_header("// CF 1875C\n");
    REQUIRE(cf_comment.has_value());
    REQUIRE(cf_comment->problem.contest_id == 1875);
    REQUIRE(cf_comment->problem.index == "C");

    const auto hash_comment = cfrc::detect_problem_from_header("# CF_1876_A\n");
    REQUIRE(hash_comment.has_value());
    REQUIRE(hash_comment->problem.contest_id == 1876);
    REQUIRE(hash_comment->problem.index == "A");

    for (const std::string path : {
             "/tmp/1873E.cpp", "/tmp/1873_E.py", "/tmp/1873-E.cpp",
             "/tmp/1873/E.cpp", "/tmp/cf_1873E.cpp"}) {
        const auto detection = cfrc::detect_problem_from_path(path);
        REQUIRE(detection.has_value());
        REQUIRE(detection->problem.contest_id == 1873);
        REQUIRE(detection->problem.index == "E");
        REQUIRE(detection->source == "filename");
        REQUIRE(detection->confidence == "medium");
    }
    REQUIRE_FALSE(cfrc::detect_problem_from_path("/tmp/main.cpp").has_value());
    REQUIRE_FALSE(cfrc::detect_problem_from_path("/tmp/12345.cpp").has_value());

    const std::vector<std::pair<std::int64_t, cfrc::ProblemRef>> submissions = {
        {100, {1873, "E"}},
        {200, {1874, "B"}},
    };
    REQUIRE(cfrc::problem_for_scratchpad_event(50, submissions)->contest_id == 1873);
    REQUIRE(cfrc::problem_for_scratchpad_event(150, submissions)->contest_id == 1874);
    REQUIRE(cfrc::problem_for_scratchpad_event(250, submissions)->contest_id == 1874);
}

TEST_CASE("Freestyle directory scan, watcher discovery and auto detection", "[session][freestyle][cli]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());
    const auto cfg = make_session_config();

    const auto watch_dir = dir.path / "watch";
    fs::create_directories(watch_dir / "nested");
    fs::create_directories(watch_dir / "build");
    fs::create_directories(watch_dir / ".hidden");
    write_file(watch_dir / "1873E.cpp", "// https://codeforces.com/contest/1873/problem/E\nint main(){}\n");
    write_file(watch_dir / "1874B.py", "print(1)\n");
    write_file(watch_dir / "notes.txt", "ignored\n");
    write_file(watch_dir / "nested" / "1875C.cpp", "int main(){}\n");
    write_file(watch_dir / "build" / "1876D.cpp", "int main(){}\n");
    write_file(watch_dir / ".hidden" / "1877E.cpp", "int main(){}\n");

    cfrc::FreestyleStartOptions options;
    options.path = watch_dir;
    options.single_file = false;
    const auto discovered = cfrc::discover_freestyle_files(cfg, options);
    REQUIRE(discovered.size() == 2);
    auto recursive_options = options;
    recursive_options.recursive = true;
    const auto recursive_files = cfrc::discover_freestyle_files(cfg, recursive_options);
    REQUIRE(recursive_files.size() == 3);

    const auto config_path = dir.path / "config.toml";
    cfrc::ConfigManager::save(cfg, config_path);
    const auto dry_run = nlohmann::json::parse(
        run_cli_json(config_path, {
            "session", "freestyle", "--dir", watch_dir.string(), "--dry-run"
        })
    );
    REQUIRE(dry_run["count"] == 2);

    const auto session = cfrc::start_freestyle_session(cfg, "tourist", options);
    REQUIRE(session.mode == cfrc::SessionMode::Freestyle);
    auto details = cfrc::describe_session(cfg, session.id);
    REQUIRE(details.has_value());
    REQUIRE(details->files.size() == 2);
    REQUIRE(details->segments.size() == 1);
    REQUIRE(details->segments[0].label == "unassigned");
    REQUIRE_FALSE(details->segments[0].confirmed);

    std::thread watcher_thread([&]() { cfrc::watch_session(cfg, session.id); });
    std::this_thread::sleep_for(std::chrono::milliseconds(220));
    write_file(watch_dir / "1873E.cpp",
               "// https://codeforces.com/contest/1873/problem/E\nint main(){ return 0; }\n");
    write_file(watch_dir / "1875C.cpp", "int main(){ return 1; }\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(420));
    cfrc::stop_session(cfg, "tourist", "", std::nullopt, false);
    watcher_thread.join();

    details = cfrc::describe_session(cfg, session.id);
    REQUIRE(details.has_value());
    REQUIRE(details->files.size() == 3);
    bool found_1873 = false;
    bool found_1874 = false;
    bool found_1875 = false;
    for (const auto& segment : details->segments) {
        if (segment.contest_id && segment.problem_index == "E" &&
            *segment.contest_id == 1873) {
            found_1873 = true;
            REQUIRE(segment.source == "url");
            REQUIRE(segment.confidence == "high");
            REQUIRE(segment.confirmed);
        }
        if (segment.contest_id && segment.problem_index == "B" &&
            *segment.contest_id == 1874) {
            found_1874 = true;
            REQUIRE(segment.confidence == "medium");
            REQUIRE_FALSE(segment.confirmed);
        }
        if (segment.contest_id && segment.problem_index == "C" &&
            *segment.contest_id == 1875) {
            found_1875 = true;
            REQUIRE(segment.problem_index == "C");
            REQUIRE_FALSE(segment.confirmed);
        }
    }
    REQUIRE(found_1873);
    REQUIRE(found_1874);
    REQUIRE(found_1875);

    const auto split = cfrc::split_freestyle_session(cfg, session.id);
    REQUIRE(split.details.session.id == session.id);
    REQUIRE(split.proposed_segments >= 2);

    const auto segments_json = nlohmann::json::parse(
        run_cli_json(config_path, {"session", "segments", session.id})
    );
    REQUIRE(segments_json.is_array());
    REQUIRE(segments_json.size() == details->segments.size());
}

TEST_CASE("Freestyle assign, confirm, merge and unassign operations", "[session][freestyle][review]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());
    const auto cfg = make_session_config();
    const auto config_path = dir.path / "config.toml";
    cfrc::ConfigManager::save(cfg, config_path);

    const auto watch_dir = dir.path / "watch";
    fs::create_directories(watch_dir);
    const auto a_path = watch_dir / "1873E.cpp";
    const auto b_path = watch_dir / "1874B.py";
    write_file(a_path, "int main(){}\n");
    write_file(b_path, "print(1)\n");

    cfrc::FreestyleStartOptions options;
    options.path = watch_dir;
    options.single_file = false;
    const auto session = cfrc::start_freestyle_session(cfg, "tourist", options);
    std::thread watcher_thread([&]() { cfrc::watch_session(cfg, session.id); });
    std::this_thread::sleep_for(std::chrono::milliseconds(180));
    write_file(a_path, "int main(){ return 2; }\n");
    write_file(b_path, "print(2)\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    cfrc::stop_session(cfg, "tourist", "", std::nullopt, false);
    watcher_thread.join();

    auto details = cfrc::describe_session(cfg, session.id);
    REQUIRE(details.has_value());
    int seg_a = 0;
    int seg_b = 0;
    for (const auto& segment : details->segments) {
        if (segment.contest_id && *segment.contest_id == 1873) {
            seg_a = segment.id;
        }
        if (segment.contest_id && *segment.contest_id == 1874) {
            seg_b = segment.id;
        }
    }
    REQUIRE(seg_a > 0);
    REQUIRE(seg_b > 0);
    REQUIRE(seg_a != seg_b);

    const auto confirmed = cfrc::confirm_session_segment(cfg, session.id, seg_a);
    REQUIRE(confirmed.confirmed);
    const auto assigned = cfrc::assign_session_file(
        cfg, session.id, b_path, 1874, "B", "", std::nullopt, std::nullopt
    );
    REQUIRE(assigned.confirmed);
    REQUIRE(assigned.source == "manual");

    const auto merged = cfrc::merge_session_segments(cfg, session.id, {seg_a, seg_b});
    REQUIRE(merged.id == seg_a);
    REQUIRE(merged.confirmed);
    details = cfrc::describe_session(cfg, session.id);
    REQUIRE(details->segments.size() <= 2);

    cfrc::unassign_session_file(cfg, session.id, b_path, std::nullopt);
    details = cfrc::describe_session(cfg, session.id);
    bool has_unassigned = false;
    for (const auto& segment : details->segments) {
        if (segment.label == "unassigned" && segment.source == "freeform") {
            has_unassigned = true;
        }
    }
    REQUIRE(has_unassigned);
    REQUIRE(details->files.size() == 2);
}

TEST_CASE("Freestyle scratchpad file splits across problem submissions", "[session][freestyle][scratchpad]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());
    const auto cfg = make_session_config();
    const auto file_path = dir.path / "scratch.cpp";
    write_file(file_path, "// start\n");

    cfrc::FreestyleStartOptions options;
    options.path = file_path;
    options.single_file = true;
    const auto session = cfrc::start_freestyle_session(cfg, "tourist", options);
    const auto t = session.started_at;

    write_file(file_path, "// first solution\n");
    REQUIRE(cfrc::snapshot_session(cfg, session.id, t + 5));
    write_file(file_path, "// second solution\n");
    REQUIRE(cfrc::snapshot_session(cfg, session.id, t + 15));

    std::thread watcher_thread([&]() { cfrc::watch_session(cfg, session.id); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    cfrc::stop_session(cfg, "tourist", "", std::nullopt, false);
    watcher_thread.join();

    cfrc::CacheDatabase database;
    database.replace_submissions(
        "tourist",
        {
            {701, 1873, "E", "OK", t + 10},
            {702, 1874, "B", "WRONG_ANSWER", t + 20},
        },
        cfg.api_url,
        cfrc::unix_now()
    );
    const auto split = cfrc::split_freestyle_session(cfg, session.id);
    bool has_1873 = false;
    bool has_1874 = false;
    for (const auto& segment : split.details.segments) {
        if (segment.contest_id && *segment.contest_id == 1873) {
            has_1873 = true;
            REQUIRE(segment.source == "inferred");
            REQUIRE(segment.confidence == "low");
            REQUIRE_FALSE(segment.confirmed);
        }
        if (segment.contest_id && *segment.contest_id == 1874) {
            has_1874 = true;
            REQUIRE(segment.source == "inferred");
            REQUIRE_FALSE(segment.confirmed);
        }
    }
    REQUIRE(has_1873);
    REQUIRE(has_1874);
}

TEST_CASE("Session polish commands: note, export, compare, feedback, storage and prune", "[session][cli][polish]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());
    const auto cfg = make_session_config();
    const auto config_path = dir.path / "config.toml";
    cfrc::ConfigManager::save(cfg, config_path);

    const auto file_path = dir.path / "main.cpp";
    write_file(file_path, "int main() {}\n");
    cfrc::SessionStartOptions options;
    options.contest_id = 1873;
    options.problem_index = "E";
    options.file_path = file_path;
    const auto session = cfrc::start_session(cfg, "tourist", options);
    std::thread watcher_thread([&]() { cfrc::watch_session(cfg, session.id); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    cfrc::stop_session(cfg, "tourist", "", std::nullopt, false);
    watcher_thread.join();

    const auto note_json = nlohmann::json::parse(
        run_cli_json(config_path, {"session", "note", session.id, "binary search bug"})
    );
    REQUIRE(note_json["note"] == "binary search bug");
    REQUIRE(cfrc::get_session(session.id)->note == "binary search bug");

    const auto export_path = dir.path / "report.md";
    const auto export_json = nlohmann::json::parse(run_cli_json(config_path, {
        "session", "export", session.id, "--format", "md", "--output", export_path.string()
    }));
    REQUIRE(export_json["format"] == "md");
    REQUIRE(fs::exists(export_path));
    std::ifstream export_in(export_path);
    std::ostringstream export_content;
    export_content << export_in.rdbuf();
    REQUIRE(export_content.str().find("# Session " + session.id) != std::string::npos);
    REQUIRE(export_content.str().find("binary search bug") != std::string::npos);

    const auto export_json_path = dir.path / "report.json";
    run_cli_json(config_path, {
        "session", "export", session.id, "--format", "json", "--output", export_json_path.string()
    });
    REQUIRE(fs::exists(export_json_path));
    std::ifstream json_in(export_json_path);
    std::ostringstream json_content;
    json_content << json_in.rdbuf();
    REQUIRE(nlohmann::json::parse(json_content.str())["id"] == session.id);

    const auto compare_json = nlohmann::json::parse(
        run_cli_json(config_path, {"session", "compare", session.id, session.id})
    );
    REQUIRE(compare_json["left"]["id"] == session.id);
    REQUIRE(compare_json["right"]["id"] == session.id);

    const auto feedback_json = nlohmann::json::parse(
        run_cli_json(config_path, {"session", "feedback", session.id, "too_easy"})
    );
    REQUIRE(feedback_json["feedback"] == "too_easy");
    cfrc::CacheDatabase database;
    const auto feedback = database.get_feedback("tourist", 1873, "E");
    REQUIRE(feedback.has_value());
    REQUIRE(feedback->kind == cfrc::FeedbackKind::TooEasy);

    const auto storage_json = nlohmann::json::parse(
        run_cli_json(config_path, {"session", "storage"})
    );
    REQUIRE(storage_json["sessions"] == 1);
    REQUIRE(storage_json["snapshots"].get<int>() >= 1);
    REQUIRE(storage_json["stored_bytes"].get<int>() > 0);

    const auto prune_json = nlohmann::json::parse(
        run_cli_json(config_path, {"session", "prune", "--older-than", "1", "--mode", "activity", "--force"})
    );
    REQUIRE(prune_json["pruned"] == 0);

    const auto data_json = nlohmann::json::parse(run_cli_json(config_path, {"data", "status"}));
    REQUIRE(data_json["sessions"] == 1);
    REQUIRE(data_json["session_storage_bytes"].get<int>() > 0);
}
