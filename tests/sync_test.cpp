// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include "cfrc/app.hpp"
#include "cfrc/domain/data.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/infra/database.hpp"
#include "cfrc/services/sync_service.hpp"
#include "helpers/mock_server.hpp"
#include "helpers/test_env.hpp"

#include <nlohmann/json.hpp>

#include <vector>

using namespace cfrc_test;

#ifndef _WIN32
TEST_CASE("sync command caches problems and submissions in SQLite", "[cli][sync]") {
    TempDir dir;
    clear_override_env();
    ScopedEnv cache_dir("CFRC_CACHE_DIR", (dir.path / "cache").string().c_str());

    const std::string problems_json = R"({
        "status": "OK",
        "result": {
            "problems": [
                {"contestId": 1, "index": "A", "name": "Problem A", "rating": 800,
                 "tags": ["implementation", "math"]},
                {"contestId": 2, "index": "B", "name": "Problem B", "rating": 1500,
                 "tags": ["dp"]},
                {"contestId": 3, "index": "C", "name": "Unrated Problem",
                 "tags": []}
            ],
            "problemStatistics": [
                {"contestId": 1, "index": "A", "solvedCount": 12345}
            ]
        }
    })";
    const std::string submissions_json = R"({
        "status": "OK",
        "result": [
            {"id": 10, "contestId": 1, "creationTimeSeconds": 100,
             "problem": {"contestId": 1, "index": "A", "name": "Problem A"},
             "verdict": "OK"},
            {"id": 11, "contestId": 2, "creationTimeSeconds": 200,
             "problem": {"contestId": 2, "index": "B", "name": "Problem B"},
             "verdict": "WRONG_ANSWER"}
        ]
    })";

    MockCodeforcesServer server;
    const auto path = dir.path / "config.toml";
    write_file(path, "[api]\nurl = \"" + server.url() + "\"\ntimeout_seconds = 5\nretries = 0\n[user]\nhandle = \"tourist\"\n");
    server.start_sequence({problems_json, submissions_json});

    std::string output;
    {
        CoutCapture capture;
        std::vector<std::string> args = {"cfrc", "-c", path.string(), "--json", "sync", "--force"};
        std::vector<char*> argv;
        argv.reserve(args.size());
        for (auto& arg : args) {
            argv.push_back(arg.data());
        }
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        output = capture.stream.str();
    }

    const auto parsed = nlohmann::json::parse(output);
    REQUIRE(parsed["handle"] == "tourist");
    REQUIRE(parsed["problems"]["count"] == 3);
    REQUIRE(parsed["problems"]["from_cache"] == false);
    REQUIRE(parsed["submissions"]["count"] == 2);
    REQUIRE(parsed["submissions"]["from_cache"] == false);

    // Second sync should use the SQLite cache without network.
    std::string cached_output;
    {
        CoutCapture capture;
        std::vector<std::string> args = {"cfrc", "-c", path.string(), "--json", "sync"};
        std::vector<char*> argv;
        argv.reserve(args.size());
        for (auto& arg : args) {
            argv.push_back(arg.data());
        }
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        cached_output = capture.stream.str();
    }
    const auto cached = nlohmann::json::parse(cached_output);
    REQUIRE(cached["problems"]["count"] == 3);
    REQUIRE(cached["problems"]["from_cache"] == true);
    REQUIRE(cached["submissions"]["count"] == 2);
    REQUIRE(cached["submissions"]["from_cache"] == true);

    cfrc::CacheDatabase database;
    const auto problems = database.load_problems();
    REQUIRE(problems.size() == 3);
    REQUIRE(problems[0].contest_id == 1);
    REQUIRE(problems[0].rating == 800);
    REQUIRE(problems[0].solved_count == 12345);
    REQUIRE(problems[0].tags == std::vector<std::string>{"implementation", "math"});
    REQUIRE_FALSE(problems[2].rating.has_value());

    const auto submissions = database.load_submissions("tourist");
    REQUIRE(submissions.size() == 2);
    REQUIRE(submissions[0].id == 10);
    REQUIRE(submissions[0].solved());
    REQUIRE_FALSE(submissions[1].solved());
}

TEST_CASE("sync falls back to stale SQLite cache on API failure", "[sync]") {
    TempDir dir;
    clear_override_env();
    ScopedEnv cache_dir("CFRC_CACHE_DIR", (dir.path / "cache").string().c_str());

    MockCodeforcesServer server;
    server.start_sequence({
        R"({"status":"OK","result":{"problems":[
            {"contestId":1,"index":"A","name":"Problem A","rating":800,"tags":["math"]}
        ]}})",
        R"({"status":"OK","result":[
            {"id":1,"contestId":1,"creationTimeSeconds":10,
             "problem":{"contestId":1,"index":"A","name":"Problem A"},"verdict":"OK"}
        ]})",
    });

    cfrc::Config cfg;
    cfg.api_url = server.url();
    cfg.api_timeout_seconds = 5;
    cfg.api_retries = 0;

    cfrc::SyncOptions force;
    force.force = true;
    const auto first = cfrc::sync_codeforces_data(cfg, "tourist", force);
    REQUIRE(first.problem_count == 1);
    REQUIRE(first.submission_count == 1);
    REQUIRE_FALSE(first.problems_stale);
    REQUIRE_FALSE(first.submissions_stale);

    const std::string failure = R"({"status":"FAILED","comment":"service unavailable"})";
    server.start_sequence({failure, failure});
    const auto failed = cfrc::sync_codeforces_data(cfg, "tourist", force);
    REQUIRE(failed.problems_from_cache);
    REQUIRE(failed.problems_stale);
    REQUIRE(failed.problem_count == 1);
    REQUIRE(failed.submissions_from_cache);
    REQUIRE(failed.submissions_stale);
    REQUIRE(failed.submission_count == 1);
}
#endif

TEST_CASE("SQLite cache stores problems, submissions and sync metadata", "[database]") {
    TempDir dir;
    const auto db_path = dir.path / "cache" / "cfrc.db";

    cfrc::CacheDatabase database(db_path);
    const std::vector<cfrc::Problem> problems = {
        {1, "A", "Alpha", 800, {"implementation", "math"}},
        {2, "B", "Beta", std::nullopt, {"dp"}},
    };
    database.replace_problems(problems, "https://example.test", 1000);

    const auto loaded_problems = database.load_problems();
    REQUIRE(loaded_problems == problems);
    const auto problem_state = database.get_sync_state("problemset");
    REQUIRE(problem_state.has_value());
    REQUIRE(problem_state->api_url == "https://example.test");
    REQUIRE(problem_state->fetched_at == 1000);
    REQUIRE(problem_state->item_count == 2);

    const std::vector<cfrc::Submission> submissions = {
        {10, 1, "A", "OK", 100},
        {11, 2, "B", "WRONG_ANSWER", 200},
    };
    database.replace_submissions("tourist", submissions, "https://example.test", 2000);

    const auto loaded_submissions = database.load_submissions("tourist");
    REQUIRE(loaded_submissions == submissions);
    const auto submission_state = database.get_sync_state("submissions", "tourist");
    REQUIRE(submission_state.has_value());
    REQUIRE(submission_state->item_count == 2);
    REQUIRE(submission_state->fetched_at == 2000);

    // Replacing a handle's submissions removes old rows.
    database.replace_submissions(
        "tourist",
        {{12, 1, "A", "OK", 300}},
        "https://example.test",
        3000
    );
    const auto replaced = database.load_submissions("tourist");
    REQUIRE(replaced.size() == 1);
    REQUIRE(replaced[0].id == 12);
    REQUIRE(database.get_sync_state("submissions", "tourist")->item_count == 1);
    REQUIRE(database.load_submissions("other").empty());
}
