// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include "cfrc/app.hpp"
#include "cfrc/domain/data.hpp"
#include "cfrc/domain/rating.hpp"
#include "cfrc/domain/recommendation.hpp"
#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/infra/database.hpp"
#include "cfrc/services/profile_builder.hpp"
#include "helpers/test_env.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <vector>

using namespace cfrc_test;

TEST_CASE("Profile builder derives solved, attempts and topic skill", "[recommendation][profile]") {
    const std::vector<cfrc::Problem> problems = {
        {1, "A", "DP Easy", 1200, {"dp"}, 100},
        {2, "B", "Math", 1600, {"math"}, 50},
        {3, "C", "DP Hard", 1900, {"dp"}, 10},
    };
    const std::vector<cfrc::Submission> submissions = {
        {1, 1, "A", "OK", 100},
        {2, 2, "B", "WRONG_ANSWER", 200},
        {3, 2, "B", "TIME_LIMIT_EXCEEDED", 300},
        {4, 3, "C", "WRONG_ANSWER", 400},
        {5, 3, "C", "WRONG_ANSWER", 500},
    };
    const std::vector<cfrc::RatingChange> history = {
        {10, "Round", 1, 1000, 1550, 1600},
    };

    const auto profile = cfrc::build_user_profile(
        "tourist",
        history,
        submissions,
        problems,
        std::nullopt
    );

    REQUIRE(profile.handle == "tourist");
    REQUIRE(profile.rating == 1600);
    REQUIRE(profile.rated_contests == 1);
    REQUIRE(profile.submission_count == 5);
    REQUIRE(profile.solved_count == 1);
    REQUIRE(profile.solved_keys.contains("1/A"));
    REQUIRE(profile.attempt_counts.at("2/B") == 2);
    REQUIRE(profile.attempt_counts.at("3/C") == 2);
    REQUIRE(profile.last_attempt_time.at("3/C") == 500);

    const auto dp_it = profile.tags.find("dp");
    REQUIRE(dp_it != profile.tags.end());
    REQUIRE(dp_it->second.attempts == 2);
    REQUIRE(dp_it->second.solved == 1);
    REQUIRE(dp_it->second.confidence > 0.0);

    const auto math_it = profile.tags.find("math");
    REQUIRE(math_it != profile.tags.end());
    REQUIRE(math_it->second.attempts == 1);
    REQUIRE(math_it->second.solved == 0);
    REQUIRE(math_it->second.skill < static_cast<double>(profile.rating));
}

TEST_CASE("Recommendation engine filters, ranks weak topics and explains", "[recommendation][engine]") {
    cfrc::UserProfile profile;
    profile.handle = "tourist";
    profile.rating = 1600;
    profile.solved_keys.insert("1/A");
    profile.tags["dp"] = cfrc::TopicSkill{"dp", 1200.0, 0.8, 5, 1, 1000};
    profile.tags["math"] = cfrc::TopicSkill{"math", 1900.0, 0.8, 5, 5, 1000};

    const std::vector<cfrc::Problem> problems = {
        {1, "A", "Solved DP", 1600, {"dp"}, 1000},
        {2, "B", "Weak DP", 1450, {"dp"}, 500},
        {3, "C", "Strong Math", 1450, {"math"}, 500},
        {4, "D", "DP Too Hard", 2200, {"dp"}, 50},
        {5, "E", "Unrated", std::nullopt, {"dp"}, 50},
    };

    cfrc::RecommendationFilters filters;
    filters.limit = 5;
    const auto recommendations = cfrc::recommend_problems(problems, profile, filters, 1000000);

    REQUIRE_FALSE(recommendations.empty());
    REQUIRE(recommendations.front().problem.key() == "2/B");
    for (const auto& rec : recommendations) {
        REQUIRE(rec.problem.key() != "1/A");
        REQUIRE(rec.problem.key() != "5/E");
        REQUIRE(rec.problem.rating.has_value());
        REQUIRE_FALSE(rec.reasons.empty());
        REQUIRE(rec.predicted_solve_probability >= 0.01);
        REQUIRE(rec.predicted_solve_probability <= 0.99);
    }

    cfrc::RecommendationFilters tag_filter;
    tag_filter.include_tags = {"math"};
    tag_filter.min_rating = 1400;
    tag_filter.max_rating = 1500;
    const auto math_only = cfrc::recommend_problems(problems, profile, tag_filter, 1000000);
    REQUIRE(math_only.size() == 1);
    REQUIRE(math_only.front().problem.key() == "3/C");

    cfrc::RecommendationFilters exclude_filter;
    exclude_filter.exclude_tags = {"math"};
    const auto without_math = cfrc::recommend_problems(problems, profile, exclude_filter, 1000000);
    for (const auto& rec : without_math) {
        REQUIRE(rec.problem.key() != "3/C");
    }

    // Multi-word tags must remain intact and match case-insensitively.
    profile.tags["binary search"] = cfrc::TopicSkill{"binary search", 1100.0, 0.8, 5, 1, 1000};
    const std::vector<cfrc::Problem> multiword_problems = {
        {10, "A", "Binary Search", 1450, {"binary search"}, 100},
    };
    cfrc::RecommendationFilters multiword_filter;
    multiword_filter.include_tags = {"Binary Search"};
    const auto multiword = cfrc::recommend_problems(
        multiword_problems,
        profile,
        multiword_filter,
        1000000
    );
    REQUIRE(multiword.size() == 1);
    REQUIRE(multiword.front().breakdown.weakness > 0.0);

    const auto again = cfrc::recommend_problems(problems, profile, filters, 1000000);
    REQUIRE(again.size() == recommendations.size());
    for (std::size_t i = 0; i < again.size(); ++i) {
        REQUIRE(again[i].problem.key() == recommendations[i].problem.key());
        REQUIRE(again[i].score == recommendations[i].score);
    }
}

TEST_CASE("Recommendation engine enforces topic diversity", "[recommendation][engine]") {
    cfrc::UserProfile profile;
    profile.handle = "tourist";
    profile.rating = 1600;

    const std::vector<cfrc::Problem> problems = {
        {1, "A", "DP 1", 1400, {"dp"}, 100},
        {2, "A", "DP 2", 1400, {"dp"}, 100},
        {3, "A", "DP 3", 1400, {"dp"}, 100},
        {4, "A", "Math 1", 1400, {"math"}, 100},
    };

    cfrc::RecommendationFilters filters;
    filters.limit = 2;
    const auto recommendations = cfrc::recommend_problems(problems, profile, filters, 1000000);

    REQUIRE(recommendations.size() == 2);
    REQUIRE(recommendations[0].problem.tags == std::vector<std::string>{"dp"});
    REQUIRE(recommendations[1].problem.tags == std::vector<std::string>{"math"});
    REQUIRE(recommendations[1].breakdown.diversity_penalty > 0.0);
}

TEST_CASE("High success rate on easier problems keeps topic skill anchored", "[recommendation][profile]") {
    std::vector<cfrc::Problem> problems;
    std::vector<cfrc::Submission> submissions;
    std::vector<cfrc::RatingChange> history = {
        {10, "Round", 1, 1500, 1620, 1600},
    };

    for (int i = 0; i < 200; ++i) {
        const int rating = 900 + (i % 4) * 100;
        problems.push_back({1000 + i, "A", "Easy " + std::to_string(i), rating, {"dp", "greedy", "math"}, 100});
        submissions.push_back({1000 + i, 1000 + i, "A", "OK", 100 + i * 100});
    }

    const auto profile = cfrc::build_user_profile(
        "MinValgen",
        history,
        submissions,
        problems,
        std::nullopt
    );

    REQUIRE(profile.rating == 1600);
    for (const auto& tag : {"dp", "greedy", "math"}) {
        const auto it = profile.tags.find(tag);
        REQUIRE(it != profile.tags.end());
        REQUIRE(it->second.attempts == 200);
        REQUIRE(it->second.solved == 200);
        REQUIRE(it->second.skill >= static_cast<double>(profile.rating) - 150.0);
        REQUIRE(it->second.skill <= static_cast<double>(profile.rating) + 150.0);
    }
}

TEST_CASE("Rating 1600 profile does not get median recommendations above 2000", "[recommendation][engine]") {
    std::vector<cfrc::Problem> history_problems;
    std::vector<cfrc::Submission> submissions;
    std::vector<cfrc::RatingChange> history = {
        {10, "Round", 1, 1500, 1620, 1600},
    };
    for (int i = 161; i < 361; ++i) {
        history_problems.push_back({i, "A", "Warmup " + std::to_string(i), 1000, {"dp", "greedy", "math"}, 100});
        submissions.push_back({i, i, "A", "OK", 100 + i * 100});
    }

    const auto profile = cfrc::build_user_profile(
        "MinValgen",
        history,
        submissions,
        history_problems,
        std::nullopt
    );

    std::vector<cfrc::Problem> catalog;
    for (int rating = 1200; rating <= 2600; rating += 100) {
        for (int variant = 0; variant < 6; ++variant) {
            catalog.push_back({
                10000 + rating + variant,
                "A",
                "Candidate " + std::to_string(rating) + "-" + std::to_string(variant),
                rating,
                {"dp", "greedy", "math"},
                100 + variant
            });
        }
    }

    cfrc::RecommendationFilters filters;
    filters.limit = 10;
    const auto recommendations = cfrc::recommend_problems(catalog, profile, filters, 1000000);
    REQUIRE(recommendations.size() == 10);

    std::vector<int> ratings;
    ratings.reserve(recommendations.size());
    for (const auto& rec : recommendations) {
        REQUIRE(rec.problem.rating.has_value());
        ratings.push_back(*rec.problem.rating);
        REQUIRE(rec.predicted_solve_probability >= 0.20);
        REQUIRE(rec.predicted_solve_probability <= 0.70);
    }
    std::sort(ratings.begin(), ratings.end());
    const double median = (ratings[4] + ratings[5]) / 2.0;
    REQUIRE(median < 2000.0);
}

TEST_CASE("Tourist-like profile mixes tagged and untagged problems with diversity", "[recommendation][engine]") {
    cfrc::UserProfile profile;
    profile.handle = "tourist";
    profile.rating = 3408;
    profile.tags["dp"] = cfrc::TopicSkill{"dp", 4500.0, 0.95, 50, 50, 1000};
    profile.tags["math"] = cfrc::TopicSkill{"math", 4400.0, 0.95, 50, 50, 1000};
    profile.tags["graphs"] = cfrc::TopicSkill{"graphs", 4300.0, 0.95, 50, 50, 1000};
    profile.tags["greedy"] = cfrc::TopicSkill{"greedy", 4200.0, 0.95, 50, 50, 1000};

    std::vector<cfrc::Problem> problems;
    for (int i = 0; i < 20; ++i) {
        problems.push_back({
            20000 + i,
            "A",
            "Untagged " + std::to_string(i),
            3500,
            {},
            200000
        });
    }
    const std::vector<std::string> tags = {"dp", "math", "graphs", "greedy"};
    for (int i = 0; i < 16; ++i) {
        problems.push_back({
            21000 + i,
            "A",
            "Tagged " + std::to_string(i),
            3500,
            {tags[static_cast<std::size_t>(i) % tags.size()]},
            50
        });
    }

    cfrc::RecommendationFilters filters;
    filters.limit = 10;
    const auto recommendations = cfrc::recommend_problems(problems, profile, filters, 1000000);
    REQUIRE(recommendations.size() == 10);

    int untagged_count = 0;
    int tagged_count = 0;
    std::set<std::vector<std::string>> distinct_tag_sets;
    std::set<int> distinct_probability_buckets;
    for (const auto& rec : recommendations) {
        if (rec.problem.tags.empty()) {
            ++untagged_count;
        } else {
            ++tagged_count;
            distinct_tag_sets.insert(rec.problem.tags);
        }
        distinct_probability_buckets.insert(
            static_cast<int>(std::lround(rec.predicted_solve_probability * 1000.0))
        );
    }

    REQUIRE(tagged_count >= 4);
    REQUIRE(untagged_count <= 6);
    REQUIRE(distinct_tag_sets.size() >= 3);
    REQUIRE(distinct_probability_buckets.size() >= 2);
}

TEST_CASE("recommend command uses cached SQLite data and emits JSON", "[cli][recommendation]") {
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

    const auto now = cfrc::unix_now();
    const std::vector<cfrc::Problem> problems = {
        {1, "A", "Solved DP", 1200, {"dp"}, 100},
        {2, "B", "Practice DP", 1400, {"dp"}, 200},
        {3, "C", "Math Problem", 1400, {"math"}, 300},
    };
    const std::vector<cfrc::Submission> submissions = {
        {1, 1, "A", "OK", now - 1000},
    };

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

    std::string output;
    {
        CoutCapture capture;
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json", "recommend", "--limit", "2"
        };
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
    REQUIRE(parsed["profile"]["rating"] == 1600);
    REQUIRE(parsed["profile"]["solved"] == 1);
    REQUIRE(parsed["recommendations"].size() == 2);
    for (const auto& item : parsed["recommendations"]) {
        REQUIRE(item["contest_id"] != 1);
        REQUIRE(item["url"].is_string());
        REQUIRE(item["breakdown"].is_object());
        REQUIRE(item["reasons"].is_array());
        REQUIRE_FALSE(item["reasons"].empty());
    }

    std::string filtered_output;
    {
        CoutCapture capture;
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json", "recommend",
            "--exclude-tags", "math", "--limit", "5"
        };
        std::vector<char*> argv;
        argv.reserve(args.size());
        for (auto& arg : args) {
            argv.push_back(arg.data());
        }
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        filtered_output = capture.stream.str();
    }
    const auto filtered = nlohmann::json::parse(filtered_output);
    REQUIRE(filtered["recommendations"].size() == 1);
    REQUIRE(filtered["recommendations"][0]["contest_id"] == 2);

    std::string hidden_output;
    {
        CoutCapture capture;
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json", "--hide-tags",
            "recommend", "--limit", "2"
        };
        std::vector<char*> argv;
        argv.reserve(args.size());
        for (auto& arg : args) {
            argv.push_back(arg.data());
        }
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        hidden_output = capture.stream.str();
    }
    const auto hidden = nlohmann::json::parse(hidden_output);
    REQUIRE(hidden["recommendations"].size() == 2);
    for (const auto& item : hidden["recommendations"]) {
        REQUIRE_FALSE(item.contains("tags"));
        const int contest_id = item["contest_id"].get<int>();
        const std::string index = item["index"].get<std::string>();
        const auto problem_it = std::find_if(
            problems.begin(), problems.end(), [&](const cfrc::Problem& problem) {
                return problem.contest_id == contest_id && problem.index == index;
            }
        );
        REQUIRE(problem_it != problems.end());
        for (const auto& reason : item["reasons"]) {
            const std::string reason_text = reason.get<std::string>();
            for (const auto& tag : problem_it->tags) {
                REQUIRE(reason_text.find(tag) == std::string::npos);
            }
        }
    }

    cfrc::Config hidden_cfg = cfrc::ConfigManager::load(config_path);
    hidden_cfg.preferences.hide_tags = true;
    cfrc::ConfigManager::save(hidden_cfg, config_path);

    std::string config_hidden_output;
    {
        CoutCapture capture;
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json", "recommend", "--limit", "2"
        };
        std::vector<char*> argv;
        argv.reserve(args.size());
        for (auto& arg : args) {
            argv.push_back(arg.data());
        }
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        config_hidden_output = capture.stream.str();
    }
    const auto config_hidden = nlohmann::json::parse(config_hidden_output);
    for (const auto& item : config_hidden["recommendations"]) {
        REQUIRE_FALSE(item.contains("tags"));
    }

    std::string shown_output;
    {
        CoutCapture capture;
        std::vector<std::string> args = {
            "cfrc", "-c", config_path.string(), "--json", "--show-tags",
            "recommend", "--limit", "2"
        };
        std::vector<char*> argv;
        argv.reserve(args.size());
        for (auto& arg : args) {
            argv.push_back(arg.data());
        }
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        shown_output = capture.stream.str();
    }
    const auto shown = nlohmann::json::parse(shown_output);
    for (const auto& item : shown["recommendations"]) {
        REQUIRE(item.contains("tags"));
    }
}
