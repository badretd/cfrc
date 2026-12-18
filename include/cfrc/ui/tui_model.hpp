#pragma once

#include <cstddef>

namespace cfrc::ui {

constexpr int kTuiTabDashboard = 0;
constexpr int kTuiTabRating = 1;
constexpr int kTuiTabRecommendations = 2;
constexpr int kTuiTabCount = 3;

struct TuiListState {
    int selected = 0;
    int scroll = 0;

    bool operator==(const TuiListState&) const = default;
};

void clamp_list(TuiListState& state, std::size_t item_count, int visible_rows);
void move_list(TuiListState& state, std::size_t item_count, int visible_rows, int delta);
int next_tab(int current, int delta, int tab_count = kTuiTabCount);

} // namespace cfrc::ui
