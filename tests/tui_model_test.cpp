#include <catch2/catch_test_macros.hpp>

#include "cfrc/domain/data.hpp"
#include "cfrc/ui/browser.hpp"
#include "cfrc/ui/tui_model.hpp"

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
    REQUIRE(cfrc::ui::next_tab(2, 1) == 0);
    REQUIRE(cfrc::ui::next_tab(0, -1) == 2);
    REQUIRE(cfrc::ui::next_tab(1, -1) == 0);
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
