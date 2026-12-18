// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include "cfrc/domain/rating.hpp"
#include "cfrc/ui/chart.hpp"

#include <string>
#include <vector>

TEST_CASE("Rating history stats, tail and dates", "[rating]") {
    const std::vector<cfrc::RatingChange> history = {
        {1, "Round 1", 100, 1600000000, 1500, 1600},
        {2, "Round 2", 50, 1601000000, 1600, 1540},
        {3, "Round 3", 20, 1602000000, 1540, 1700},
    };

    const auto stats = cfrc::compute_rating_stats(history);
    REQUIRE(stats.contest_count == 3);
    REQUIRE(stats.current_rating == 1700);
    REQUIRE(stats.min_rating == 1540);
    REQUIRE(stats.max_rating == 1700);
    REQUIRE(stats.best_delta == 160);
    REQUIRE(stats.worst_delta == -60);

    const auto last_two = cfrc::tail_history(history, 2);
    REQUIRE(last_two.size() == 2);
    REQUIRE(last_two.front().contest_id == 2);
    REQUIRE(last_two.back().contest_id == 3);
    REQUIRE(cfrc::tail_history(history, 0).size() == 3);

    REQUIRE(cfrc::format_contest_date(1600000000) == "2020-09-13");
    REQUIRE(cfrc::format_contest_date(0) == "-");
}

TEST_CASE("Rating graph renders Unicode, ASCII and empty history", "[rating]") {
    const std::vector<cfrc::RatingChange> history = {
        {1, "Round 1", 100, 1600000000, 1500, 1600},
        {2, "Round 2", 50, 1601000000, 1600, 1540},
        {3, "Round 3", 20, 1602000000, 1540, 1700},
    };

    cfrc::RatingGraphOptions options;
    options.width = 60;
    options.height = 8;

    const auto braille = cfrc::render_rating_graph(history, options);
    REQUIRE(braille.size() >= 9);
    std::string braille_joined;
    for (const auto& line : braille) {
        braille_joined += line;
        braille_joined += '\n';
    }
    REQUIRE(braille_joined.find("1750") != std::string::npos);
    REQUIRE(braille_joined.find("2020-09-13") != std::string::npos);

    options.ascii = true;
    const auto ascii = cfrc::render_rating_graph(history, options);
    std::string ascii_joined;
    for (const auto& line : ascii) {
        ascii_joined += line;
        ascii_joined += '\n';
    }
    REQUIRE(ascii_joined.find('*') != std::string::npos);

    const auto empty = cfrc::render_rating_graph({}, options);
    REQUIRE(empty.size() == 1);
    REQUIRE(empty.front().find("No rating history") != std::string::npos);
}
