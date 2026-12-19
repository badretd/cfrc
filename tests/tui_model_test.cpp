// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include "cfrc/domain/data.hpp"
#include "cfrc/ui/browser.hpp"
#include "cfrc/ui/format.hpp"
#include "cfrc/ui/tui_model.hpp"

#include <unordered_map>
#include <unordered_set>
#include <vector>

TEST_CASE("TUI list selection and scrolling stay in bounds", "[tui]") {
    cfrc::ui::TuiListState state;
    cfrc::ui::clamp_list(state, 0, 5);
    REQUIRE(state.selected == 0);
    REQUIRE(state.scroll == 0);

    cfrc::ui::clamp_list(state, 12, 5);
    REQUIRE(state.selected == 0);
    REQUIRE(state.scroll == 0);

    cfrc::ui::move_list(state, 12, 5, 1);
    REQUIRE(state.selected == 1);
    cfrc::ui::move_list(state, 12, 5, 4);
    REQUIRE(state.selected == 5);
    REQUIRE(state.scroll == 1);

    cfrc::ui::move_list(state, 12, 5, 100);
    REQUIRE(state.selected == 11);
    REQUIRE(state.scroll == 7);

    cfrc::ui::move_list(state, 12, 5, -100);
    REQUIRE(state.selected == 0);
    REQUIRE(state.scroll == 0);

    state.selected = 100;
    cfrc::ui::clamp_list(state, 3, 5);
    REQUIRE(state.selected == 2);
    REQUIRE(state.scroll == 0);
}

TEST_CASE("TUI tab cycling wraps correctly", "[tui]") {
    REQUIRE(cfrc::ui::next_tab(0, 1) == 1);
    REQUIRE(cfrc::ui::next_tab(1, 1) == 2);
    REQUIRE(cfrc::ui::next_tab(2, 1) == 3);
    REQUIRE(cfrc::ui::next_tab(5, 1) == 6);
    REQUIRE(cfrc::ui::next_tab(6, 1) == 0);
    REQUIRE(cfrc::ui::next_tab(0, -1) == 6);
    REQUIRE(cfrc::ui::next_tab(1, -1) == 0);
    REQUIRE(cfrc::ui::kTuiTabSession == 5);
    REQUIRE(cfrc::ui::kTuiTabSettings == 6);
}

TEST_CASE("TUI problem and submission filters work", "[tui]") {
    const cfrc::Problem p1{1, "A", "Binary Search", 1200, {"binary search"}, 100};
    const cfrc::Problem p2{2, "B", "Math", 1500, {"math"}, 100};

    std::unordered_set<std::string> solved{"1/A"};
    std::unordered_map<std::string, int> attempts{{"1/A", 1}, {"2/B", 2}};

    REQUIRE(cfrc::ui::problem_matches(p1, solved, attempts, cfrc::ui::ProblemFilter::All, ""));
    REQUIRE(cfrc::ui::problem_matches(p2, solved, attempts, cfrc::ui::ProblemFilter::Unsolved, ""));
    REQUIRE_FALSE(cfrc::ui::problem_matches(p1, solved, attempts, cfrc::ui::ProblemFilter::Unsolved, ""));
    REQUIRE(cfrc::ui::problem_matches(p1, solved, attempts, cfrc::ui::ProblemFilter::Solved, ""));
    REQUIRE(cfrc::ui::problem_matches(p2, solved, attempts, cfrc::ui::ProblemFilter::Attempted, ""));
    REQUIRE(cfrc::ui::problem_matches(p1, solved, attempts, cfrc::ui::ProblemFilter::All, "binary search"));
    REQUIRE(cfrc::ui::problem_matches(p2, solved, attempts, cfrc::ui::ProblemFilter::All, "2b"));
    REQUIRE_FALSE(cfrc::ui::problem_matches(p2, solved, attempts, cfrc::ui::ProblemFilter::All, "dp"));

    const std::vector<cfrc::Submission> submissions = {
        {1, 1, "A", "OK", 100},
        {2, 2, "B", "WRONG_ANSWER", 200},
    };
    const auto all = cfrc::ui::filter_submissions(submissions, cfrc::ui::SubmissionFilter::All);
    REQUIRE(all.size() == 2);
    REQUIRE(all[0] == 1);
    REQUIRE(all[1] == 0);
    REQUIRE(cfrc::ui::filter_submissions(submissions, cfrc::ui::SubmissionFilter::Solved) ==
            std::vector<std::size_t>{0});
    REQUIRE(cfrc::ui::filter_submissions(submissions, cfrc::ui::SubmissionFilter::Failed) ==
            std::vector<std::size_t>{1});

    const auto stats = cfrc::ui::compute_topic_stats(
        submissions,
        {p1, p2}
    );
    REQUIRE(stats.size() == 2);
    REQUIRE(stats[0].tag == "math");
    REQUIRE(stats[0].attempts == 1);
    REQUIRE(stats[0].solved == 0);
    REQUIRE(stats[1].tag == "binary search");
    REQUIRE(stats[1].solved == 1);
}

TEST_CASE("Problem URLs are generated correctly", "[tui]") {
    const cfrc::Problem problem{1873, "E", "Building an Aquarium", 1400, {"binary search"}, 100};
    REQUIRE(
        cfrc::ui::problem_url(problem) ==
        "https://codeforces.com/problemset/problem/1873/E"
    );
    REQUIRE(
        cfrc::ui::submit_url(problem) ==
        "https://codeforces.com/contest/1873/submit/E"
    );
}

TEST_CASE("Tag reasons are redacted when tags are hidden", "[tui][format]") {
    const std::vector<std::string> reasons = {
        "difficulty fits learning zone (predicted solve probability ~42%)",
        "targets weak topic: binary search (estimated skill 1400)",
        "unexplored topic: dp",
        "adds variety in: graphs (2 attempts)",
        "matches your interest: dp",
    };
    const auto redacted = cfrc::ui::redact_tag_reasons(reasons, {"binary search", "dp", "graphs"});
    REQUIRE(redacted.size() == reasons.size());
    REQUIRE(redacted[0] == reasons[0]);
    REQUIRE(redacted[1] == "targets weak topic (estimated skill 1400)");
    REQUIRE(redacted[2] == "unexplored topic");
    REQUIRE(redacted[3] == "adds variety (2 attempts)");
    REQUIRE(redacted[4] == "matches your interest");

    std::string joined;
    for (const auto& reason : redacted) {
        joined += reason + "\n";
    }
    REQUIRE(joined.find("binary search") == std::string::npos);
    REQUIRE(joined.find("dp") == std::string::npos);
    REQUIRE(joined.find("graphs") == std::string::npos);
}

TEST_CASE("Session snapshot diff helper finds previous snapshot for the same file", "[tui][session]") {
    std::vector<cfrc::SessionSnapshot> snapshots(4);
    snapshots[0].id = 1;
    snapshots[0].file_id = 10;
    snapshots[1].id = 2;
    snapshots[1].file_id = 20;
    snapshots[2].id = 3;
    snapshots[2].file_id = 10;
    snapshots[3].id = 4;
    snapshots[3].file_id = 20;

    REQUIRE(cfrc::ui::previous_snapshot_for_file(snapshots, 0) == -1);
    REQUIRE(cfrc::ui::previous_snapshot_for_file(snapshots, 1) == -1);
    REQUIRE(cfrc::ui::previous_snapshot_for_file(snapshots, 2) == 0);
    REQUIRE(cfrc::ui::previous_snapshot_for_file(snapshots, 3) == 1);
    REQUIRE(cfrc::ui::previous_snapshot_for_file(snapshots, 99) == -1);
}
