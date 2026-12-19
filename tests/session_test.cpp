// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include "cfrc/app.hpp"
#include "cfrc/domain/session.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/infra/database.hpp"
#include "cfrc/infra/file_watcher.hpp"
#include "cfrc/services/session_service.hpp"
#include "helpers/test_env.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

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
