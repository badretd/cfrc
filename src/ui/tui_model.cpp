#include "cfrc/ui/tui_model.hpp"

#include <algorithm>
#include <cstddef>

namespace cfrc::ui {

void clamp_list(TuiListState& state, std::size_t item_count, int visible_rows) {
    const int visible = std::max(1, visible_rows);
    if (item_count == 0) {
        state.selected = 0;
        state.scroll = 0;
        return;
    }

    const int count = static_cast<int>(item_count);
    state.selected = std::clamp(state.selected, 0, count - 1);
    if (state.selected < state.scroll) {
        state.scroll = state.selected;
    }
    if (state.selected >= state.scroll + visible) {
        state.scroll = state.selected - visible + 1;
    }
    const int max_scroll = std::max(0, count - visible);
    state.scroll = std::clamp(state.scroll, 0, max_scroll);
}

void move_list(TuiListState& state, std::size_t item_count, int visible_rows, int delta) {
    if (item_count == 0) {
        state.selected = 0;
        state.scroll = 0;
        return;
    }
    clamp_list(state, item_count, visible_rows);
    const int count = static_cast<int>(item_count);
    state.selected = std::clamp(state.selected + delta, 0, count - 1);
    clamp_list(state, item_count, visible_rows);
}

int next_tab(int current, int delta, int tab_count) {
    if (tab_count <= 0) {
        return 0;
    }
    int next = (current + delta) % tab_count;
    if (next < 0) {
        next += tab_count;
    }
    return next;
}

} // namespace cfrc::ui
