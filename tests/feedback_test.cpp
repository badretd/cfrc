// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include "cfrc/app.hpp"
#include "cfrc/domain/feedback.hpp"
#include "cfrc/domain/recommendation.hpp"
#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/infra/database.hpp"
#include "cfrc/services/feedback_service.hpp"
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

void seed_recommendation_cache(
    const cfrc::Config& cfg,
    const fs::path& cache_dir,
    const std::vector<cfrc::Problem>& problems,
    const std::vector<cfrc::Submission>& submissions = {}
) {
    const auto now = cfrc::unix_now();
    cfrc::CacheDatabase database;
    database.replace_problems(problems, cfg.api_url, now);
    database.replace_submissions("tourist", submissions, cfg.api_url, now);
    cfrc::save_rating_cache(
        cfrc::RatingCacheEntry{
            "tourist",
            cfg.api_url,
            now,
            {{1, "Round", 1, now - 500, 1550, 1600}},
        },
        cache_dir
    );
}

} // namespace

TEST_CASE("SQLite feedback and recommendation history roundtrip", "[database][feedback]") {
    TempDir dir;
    cfrc::CacheDatabase database(dir.path / "cache" / "cfrc.db");

    const cfrc::FeedbackEntry entry{"tourist", 1873, "E", cfrc::FeedbackKind::TooHard, 1000};
    database.set_feedback(entry);
    const auto loaded = database.get_feedback("tourist", 1873, "E");
    REQUIRE(loaded.has_value());
    REQUIRE(*loaded == entry);
    REQUIRE(database.load_feedback("tourist").size() == 1);

    // Updating feedback overwrites the kind.
    cfrc::FeedbackEntry updated = entry;
    updated.kind = cfrc::FeedbackKind::Interested;
    updated.created_at = 2000;
    database.set_feedback(updated);
    REQUIRE(database.get_feedback("tourist", 1873, "E")->kind == cfrc::FeedbackKind::Interested);
    REQUIRE(database.load_feedback("tourist").size() == 1);

    cfrc::Recommendation rec1;
    rec1.problem = {1873, "E", "Building an Aquarium", 1400, {"binary search"}, 100};
    rec1.score = 0.8;
    cfrc::Recommendation rec2;
    rec2.problem = {1873, "F", "Another Problem", 1500, {"math"}, 100};
    rec2.score = 0.6;

    database.record_recommendations("tourist", {rec1, rec2}, 3000);
    const auto history = database.load_recommendation_history("tourist");
    REQUIRE(history.size() == 2);
    REQUIRE(history[0].contest_id == 1873);
    REQUIRE(history[0].problem_index == "E");
    REQUIRE(history[0].score == 0.8);
    REQUIRE(history[1].problem_index == "F");

    REQUIRE(database.remove_feedback("tourist", 1873, "E"));
    REQUIRE_FALSE(database.get_feedback("tourist", 1873, "E").has_value());
    REQUIRE_FALSE(database.remove_feedback("tourist", 1873, "E"));

    database.set_feedback(entry);
    database.clear_feedback("tourist");
    REQUIRE(database.load_feedback("tourist").empty());
}

TEST_CASE("Recommendation engine applies feedback filters and boosts", "[recommendation][feedback]") {
    cfrc::UserProfile profile;
    profile.handle = "tourist";
    profile.rating = 1600;

    const std::vector<cfrc::Problem> problems = {
        {1, "A", "Skipped DP", 1400, {"dp"}, 100},
        {2, "B", "Math Problem", 1400, {"math"}, 100},
        {3, "C", "DP Problem", 1400, {"dp"}, 100},
    };

    cfrc::RecommendationFilters filters;
    filters.limit = 1;
    filters.excluded_keys.insert("1/A");
    filters.tag_boost["math"] = 1.0;
    const auto recommendations = cfrc::recommend_problems(problems, profile, filters, 1000000);

    REQUIRE(recommendations.size() == 1);
    REQUIRE(recommendations.front().problem.key() == "2/B");
    REQUIRE(recommendations.front().breakdown.feedback_boost == 1.0);
    REQUIRE_FALSE(recommendations.front().reasons.empty());
}

TEST_CASE("preferences and config CLI commands update and validate config", "[cli][preferences]") {
    TempDir dir;
    clear_override_env();
    const auto config_path = dir.path / "config.toml";
    cfrc::Config cfg;
    cfg.handle = "tourist";
    cfg.timezone = "UTC";
    cfrc::ConfigManager::save(cfg, config_path);

    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "preferences", "set", "default_limit", "3"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    }
    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "preferences", "set", "include_tags", "DP, Graphs"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    }
    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "preferences", "set", "target_solve_probability", "0.55"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    }

    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "preferences", "set", "hide_tags", "true"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    }

    cfrc::Config persisted = cfrc::ConfigManager::load(config_path);
    REQUIRE(persisted.preferences.default_limit == 3);
    REQUIRE(persisted.preferences.hide_tags);
    REQUIRE(persisted.preferences.target_solve_probability == 0.55);
    REQUIRE(persisted.preferences.include_tags == std::vector<std::string>{"dp", "graphs"});

    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json", "preferences", "show"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        const auto output = nlohmann::json::parse(capture.stream.str());
        REQUIRE(output["default_limit"] == 3);
        REQUIRE(output["include_tags"] == nlohmann::json::array({"dp", "graphs"}));
        REQUIRE(output["hide_tags"] == true);
    }
    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json", "config", "show"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        const auto output = nlohmann::json::parse(capture.stream.str());
        REQUIRE(output["preferences"]["default_limit"] == 3);
        REQUIRE(output["preferences"]["hide_tags"] == true);
        REQUIRE(output["user"]["handle"] == "tourist");
    }
    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "config", "path"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        REQUIRE(capture.stream.str().find(config_path.string()) != std::string::npos);
    }
    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "config", "validate"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        REQUIRE(capture.stream.str().find("valid") != std::string::npos);
    }
    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "preferences", "reset"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    }
    persisted = cfrc::ConfigManager::load(config_path);
    REQUIRE(persisted.preferences == cfrc::UserPreferences{});
}

TEST_CASE("feedback CLI affects recommendations and records history", "[cli][feedback]") {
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
    cfrc::ConfigManager::save(cfg, config_path);
    seed_recommendation_cache(
        cfg,
        cache_dir,
        {
            {1, "A", "Skip Me", 1400, {"dp"}, 100},
            {2, "B", "Practice DP", 1400, {"dp"}, 200},
            {3, "C", "Math Problem", 1400, {"math"}, 300},
        }
    );

    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "feedback", "set", "1A", "skip"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    }
    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "feedback", "set", "3C", "too_easy"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    }
    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json", "feedback", "list"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        const auto output = nlohmann::json::parse(capture.stream.str());
        REQUIRE(output["feedback"].size() == 2);
    }

    std::string recommend_output;
    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json", "recommend", "--limit", "5"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        recommend_output = capture.stream.str();
    }
    const auto recommendations = nlohmann::json::parse(recommend_output);
    REQUIRE(recommendations["recommendations"].size() == 1);
    REQUIRE(recommendations["recommendations"][0]["contest_id"] == 2);

    cfrc::CacheDatabase database;
    REQUIRE(database.load_recommendation_history("tourist").size() == 1);

    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "feedback", "clear", "1A"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    }
    REQUIRE(cfrc::list_feedback("tourist").size() == 1);
    {
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "feedback", "clear", "--all"
        };
        auto argv = make_argv(args);
        CoutCapture capture;
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    }
    REQUIRE(cfrc::list_feedback("tourist").empty());
}
