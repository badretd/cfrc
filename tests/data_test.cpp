// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include "cfrc/app.hpp"
#include "cfrc/domain/feedback.hpp"
#include "cfrc/domain/preferences.hpp"
#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/infra/database.hpp"
#include "cfrc/services/data_service.hpp"
#include "helpers/test_env.hpp"

#include <nlohmann/json.hpp>

#include <string>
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

void seed_data(const cfrc::Config& cfg, const fs::path& cache_dir) {
    const auto now = cfrc::unix_now();
    cfrc::CacheDatabase database;
    database.replace_problems(
        {
            {1, "A", "Problem A", 1400, {"dp"}, 100},
            {2, "B", "Problem B", 1500, {"math"}, 100},
        },
        cfg.api_url,
        now
    );
    database.replace_submissions(
        "tourist",
        {
            {10, 1, "A", "OK", now - 100},
            {11, 2, "B", "WRONG_ANSWER", now - 50},
        },
        cfg.api_url,
        now
    );
    database.set_feedback(
        cfrc::FeedbackEntry{"tourist", 2, "B", cfrc::FeedbackKind::Skip, now}
    );
    cfrc::Recommendation rec;
    rec.problem = {1, "A", "Problem A", 1400, {"dp"}, 100};
    rec.score = 0.7;
    database.record_recommendations("tourist", {rec}, now);
    cfrc::save_rating_cache(
        cfrc::RatingCacheEntry{
            "tourist",
            cfg.api_url,
            now,
            {{1, "Round", 1, now - 500, 1500, 1600}},
        },
        cache_dir
    );
}

} // namespace

TEST_CASE("Data status and reset recommendations CLI", "[cli][data]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());

    const auto config_path = dir.path / "config.toml";
    cfrc::Config cfg;
    cfg.handle = "tourist";
    cfg.rating = 1600;
    cfg.timezone = "UTC";
    cfg.api_url = "https://codeforces.com";
    cfg.preferences.default_limit = 4;
    cfrc::ConfigManager::save(cfg, config_path);
    seed_data(cfg, cache_dir);

    std::string status_output;
    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json", "data", "status"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        status_output = capture.stream.str();
    }
    const auto status = nlohmann::json::parse(status_output);
    REQUIRE(status["handle"] == "tourist");
    REQUIRE(status["problems"] == 2);
    REQUIRE(status["submissions"] == 2);
    REQUIRE(status["feedback"] == 1);
    REQUIRE(status["recommendation_history"] == 1);
    REQUIRE(status["rating_cache_present"] == true);

    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json",
            "data", "reset-recommendations", "--preferences"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    }
    const auto after_reset = cfrc::get_data_status(cfg, "tourist", config_path.string());
    REQUIRE(after_reset.feedback == 0);
    REQUIRE(after_reset.recommendation_history == 0);
    REQUIRE(after_reset.submissions == 2);
    REQUIRE(after_reset.rating_cache_present == true);
    REQUIRE(cfrc::ConfigManager::load(config_path).preferences == cfrc::UserPreferences{});

    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json", "data", "delete-submissions"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    }
    const auto after_submissions = cfrc::get_data_status(cfg, "tourist", config_path.string());
    REQUIRE(after_submissions.submissions == 0);
    REQUIRE(after_submissions.problems == 2);

    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json", "data", "delete-user"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    }
    const auto after_user = cfrc::get_data_status(cfg, "tourist", config_path.string());
    REQUIRE(after_user.submissions == 0);
    REQUIRE(after_user.feedback == 0);
    REQUIRE(after_user.recommendation_history == 0);
    REQUIRE_FALSE(after_user.rating_cache_present);
    REQUIRE(after_user.problems == 2);
    REQUIRE(fs::exists(config_path));

    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json", "data", "clear-cache"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    }
    const auto after_clear = cfrc::get_data_status(cfg, "tourist", config_path.string());
    REQUIRE(after_clear.problems == 0);
    REQUIRE(after_clear.submissions == 0);
}

TEST_CASE("delete-user can remove config file explicitly", "[cli][data]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";
    ScopedEnv cache_dir_env("CFRC_CACHE_DIR", cache_dir.string().c_str());
    const auto config_path = dir.path / "config.toml";
    cfrc::Config cfg;
    cfg.handle = "tourist";
    cfg.timezone = "UTC";
    cfrc::ConfigManager::save(cfg, config_path);
    seed_data(cfg, cache_dir);

    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json", "data", "delete-user", "--config"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        const auto output = nlohmann::json::parse(capture.stream.str());
        REQUIRE(output["config_deleted"] == true);
    }
    REQUIRE_FALSE(fs::exists(config_path));
}
