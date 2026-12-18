// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include "cfrc/app.hpp"
#include "cfrc/domain/rating.hpp"
#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/codeforces.hpp"
#include "cfrc/infra/config.hpp"
#include "helpers/mock_server.hpp"
#include "helpers/test_env.hpp"

#include <nlohmann/json.hpp>

#include <vector>

using namespace cfrc_test;

TEST_CASE("Test version", "[cli]") {
    const char* argv[] = {"cfrc", "--version"};
    REQUIRE(cfrc::run_app(2, const_cast<char**>(argv)) == 0);
}

#ifndef _WIN32
TEST_CASE("init command fetches rating and fills timezone", "[cli]") {
    TempDir dir;
    clear_override_env();

    MockCodeforcesServer server;
    const auto path = dir.path / "config.toml";
    write_file(path, "[api]\nurl = \"" + server.url() + "\"\ntimeout_seconds = 5\nretries = 0\n");
    server.start(R"({"status":"OK","result":[{"handle":"codeforces_user","rating":2345}]})");

    std::vector<std::string> args = {"cfrc", "-c", path.string(), "init", "-u", "codeforces_user", "--force"};
    std::vector<char*> argv;
    argv.reserve(args.size());
    for (auto& arg : args) {
        argv.push_back(arg.data());
    }

    REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    REQUIRE(fs::exists(path));

    const auto cfg = cfrc::ConfigManager::load(path);
    REQUIRE(cfg.handle.has_value());
    REQUIRE(*cfg.handle == "codeforces_user");
    REQUIRE(cfg.rating.has_value());
    REQUIRE(*cfg.rating == 2345);
    REQUIRE(cfg.timezone == cfrc::detect_system_timezone());
}

TEST_CASE("Codeforces rating history is parsed, sorted and rendered as JSON", "[rating][cli]") {
    TempDir dir;
    clear_override_env();
    ScopedEnv cache_dir("CFRC_CACHE_DIR", (dir.path / "cache").string().c_str());
    MockCodeforcesServer server;
    const auto path = dir.path / "config.toml";
    write_file(path, "[api]\nurl = \"" + server.url() + "\"\ntimeout_seconds = 5\nretries = 0\n[user]\nhandle = \"tourist\"\n");
    server.start(R"({
        "status": "OK",
        "result": [
            {"contestId": 2, "contestName": "Second", "handle": "tourist", "rank": 5,
             "ratingUpdateTimeSeconds": 1601000000, "oldRating": 1600, "newRating": 1540},
            {"contestId": 1, "contestName": "First", "handle": "tourist", "rank": 1,
             "ratingUpdateTimeSeconds": 1600000000, "oldRating": 1500, "newRating": 1600},
            {"contestId": 3, "contestName": "Third", "handle": "tourist", "rank": 2,
             "ratingUpdateTimeSeconds": 1602000000, "oldRating": 1540, "newRating": 1700}
        ]
    })");

    const auto history = cfrc::fetch_rating_history(server.url(), "tourist", 5, 0);
    REQUIRE(history.size() == 3);
    REQUIRE(history[0].contest_id == 1);
    REQUIRE(history[1].contest_id == 2);
    REQUIRE(history[2].contest_id == 3);
    REQUIRE(history[2].delta() == 160);

    MockCodeforcesServer cli_server;
    write_file(path, "[api]\nurl = \"" + cli_server.url() + "\"\ntimeout_seconds = 5\nretries = 0\n[user]\nhandle = \"tourist\"\n");
    cli_server.start(R"({"status":"OK","result":[
        {"contestId":1,"contestName":"First","handle":"tourist","rank":1,
         "ratingUpdateTimeSeconds":1600000000,"oldRating":1500,"newRating":1600}
    ]})");

    std::string output;
    {
        CoutCapture capture;
        std::vector<std::string> args = {"cfrc", "-c", path.string(), "--json", "rating", "--table"};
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
    REQUIRE(parsed["current_rating"] == 1600);
    REQUIRE(parsed["from_cache"] == false);
    REQUIRE(parsed["contests"].size() == 1);
    REQUIRE(parsed["contests"][0]["delta"] == 100);
    REQUIRE(fs::exists(cfrc::rating_cache_path("tourist", dir.path / "cache")));

    // Second invocation should be served from the local cache without network.
    std::string cached_output;
    {
        CoutCapture capture;
        std::vector<std::string> args = {"cfrc", "-c", path.string(), "--json", "rating", "--table"};
        std::vector<char*> argv;
        argv.reserve(args.size());
        for (auto& arg : args) {
            argv.push_back(arg.data());
        }
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        cached_output = capture.stream.str();
    }
    const auto cached = nlohmann::json::parse(cached_output);
    REQUIRE(cached["from_cache"] == true);
    REQUIRE(cached["contests"].size() == 1);
}
#endif
