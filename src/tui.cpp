#include "cfrc/tui.hpp"

#include "cfrc/cache.hpp"
#include "cfrc/chart.hpp"
#include "cfrc/rating_service.hpp"
#include "cfrc/sync_service.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/terminal.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace cfrc {

namespace {

using namespace ftxui;

constexpr int kTabDashboard = 0;
constexpr int kTabRating = 1;

struct SharedData {
    std::mutex mutex;
    RatingHistoryResult result;
    std::string error;
    bool loading = false;
    bool has_data = false;
    std::thread worker;
    std::atomic<bool> exit_requested{false};
};

struct UiState {
    int tab = kTabDashboard;
    int selected = 0;
    int scroll = 0;
};

struct Snapshot {
    RatingHistoryResult result;
    std::string error;
    bool loading = false;
    bool has_data = false;
};

Snapshot take_snapshot(const std::shared_ptr<SharedData>& shared) {
    std::lock_guard<std::mutex> lock(shared->mutex);
    return Snapshot{shared->result, shared->error, shared->loading, shared->has_data};
}

std::size_t contest_count(const std::shared_ptr<SharedData>& shared) {
    std::lock_guard<std::mutex> lock(shared->mutex);
    return shared->result.contests.size();
}

std::string format_delta(int delta) {
    if (delta > 0) {
        return "+" + std::to_string(delta);
    }
    return std::to_string(delta);
}

std::string pad_right(std::string value, std::size_t width) {
    if (value.size() < width) {
        value.append(width - value.size(), ' ');
    }
    return value;
}

std::string pad_left(std::string value, std::size_t width) {
    if (value.size() < width) {
        value.insert(0, width - value.size(), ' ');
    }
    return value;
}

std::string truncate_text(std::string value, std::size_t width) {
    if (value.size() <= width) {
        return value;
    }
    if (width <= 3) {
        return value.substr(0, width);
    }
    return value.substr(0, width - 3) + "...";
}

Element styled_text(const std::string& value, Color color, bool use_color) {
    auto element = text(value);
    if (use_color) {
        element = element | ftxui::color(color);
    }
    return element;
}

Element accent_text(const std::string& value, bool use_color) {
    return styled_text(value, Color::CyanLight, use_color);
}

std::string current_rating_text(const Snapshot& snapshot, const std::optional<int>& fallback) {
    if (!snapshot.result.contests.empty()) {
        return std::to_string(compute_rating_stats(snapshot.result.contests).current_rating);
    }
    if (fallback) {
        return std::to_string(*fallback);
    }
    return "unrated";
}

std::string cache_status_text(const Snapshot& snapshot) {
    if (snapshot.loading) {
        return "refreshing";
    }
    if (!snapshot.has_data) {
        return "none";
    }
    const auto date = format_contest_date(snapshot.result.fetched_at);
    if (snapshot.result.from_cache && snapshot.result.stale) {
        return "stale \xC2\xB7 " + date;
    }
    if (snapshot.result.from_cache) {
        return "cached \xC2\xB7 " + date;
    }
    return "live \xC2\xB7 " + date;
}

int contest_column_width(int terminal_columns) {
    const int available = std::max(40, terminal_columns - 2);
    return std::clamp(available - 37, 18, 50);
}

Element contest_table_header(int contest_width, bool use_color) {
    Element header = hbox({
        text("  "),
        text(pad_right("Date", 10)),
        text("  "),
        text(pad_right("Contest", static_cast<std::size_t>(contest_width))),
        text("  "),
        text(pad_left("Rank", 5)),
        text("  "),
        text(pad_left("Delta", 6)),
        text("  "),
        text(pad_left("Rating", 6)),
    });
    (void)use_color;
    return header | dim;
}

Element contest_table_row(
    const RatingChange& contest,
    int contest_width,
    bool selected,
    bool use_color
) {
    const std::string marker = selected ? "\xE2\x80\xBA " : "  "; // "› "
    Element marker_element = selected ? accent_text(marker, use_color) : text(marker);

    Element name = text(pad_right(
        truncate_text(contest.contest_name, static_cast<std::size_t>(contest_width)),
        static_cast<std::size_t>(contest_width)
    ));
    if (selected) {
        name = name | bold;
    }

    const std::string delta_text = pad_left(format_delta(contest.delta()), 6);
    Element delta = text(delta_text);
    if (use_color && contest.delta() != 0) {
        delta = delta | ftxui::color(contest.delta() > 0 ? Color::Green : Color::Red);
    }

    Element row = hbox({
        marker_element,
        text(pad_right(format_contest_date(contest.update_time_seconds), 10)),
        text("  "),
        name,
        text("  "),
        text(pad_left(std::to_string(contest.rank), 5)),
        text("  "),
        delta,
        text("  "),
        text(pad_left(std::to_string(contest.new_rating), 6)),
    });
    if (selected) {
        row = row | bold;
    }
    return row;
}

Element section_label(const std::string& title) {
    return text(title) | dim;
}

Element overview_row(const std::string& label, Element value) {
    return hbox({
        text("  "),
        text(label) | dim | size(WIDTH, EQUAL, 12),
        value,
    });
}

Element render_dashboard(
    const Snapshot& snapshot,
    const Config& cfg,
    const std::string& handle,
    bool use_color
) {
    const auto& contests = snapshot.result.contests;
    const auto stats = compute_rating_stats(contests);
    const std::string rating_value = current_rating_text(snapshot, cfg.rating);
    const int term_width = Terminal::Size().dimx;
    const int term_height = Terminal::Size().dimy;
    const int contest_width = contest_column_width(term_width);

    Elements rows;
    rows.push_back(section_label("Overview"));
    rows.push_back(overview_row("Handle", text(handle)));
    rows.push_back(overview_row(
        "Rating",
        hbox({
            text(rating_value) | bold,
            contests.empty()
                ? text("")
                : text("   max " + std::to_string(stats.max_rating) +
                       "  \xC2\xB7  " + std::to_string(stats.contest_count) + " contests") | dim,
        })
    ));
    rows.push_back(overview_row(
        "Best/worst",
        hbox({
            styled_text(format_delta(contests.empty() ? 0 : stats.best_delta),
                        Color::Green, use_color),
            text("  \xC2\xB7  ") | dim,
            styled_text(format_delta(contests.empty() ? 0 : stats.worst_delta),
                        Color::Red, use_color),
        })
    ));
    rows.push_back(overview_row("Timezone", text(cfg.timezone)));
    rows.push_back(overview_row(
        "Cache",
        hbox({
            styled_text(
                cache_status_text(snapshot),
                snapshot.result.stale ? Color::Yellow : Color::GrayLight,
                use_color
            ),
        })
    ));

    if (!snapshot.error.empty()) {
        rows.push_back(text(" "));
        rows.push_back(styled_text("! " + snapshot.error, Color::Yellow, use_color));
    }

    if (!snapshot.has_data) {
        rows.push_back(text(" "));
        rows.push_back(text(snapshot.loading
            ? "Loading rating history..."
            : "No rating data yet. Press r to fetch from Codeforces.") | dim);
        return vbox(std::move(rows)) | flex;
    }

    rows.push_back(text(" "));
    rows.push_back(section_label("Recent contests"));
    rows.push_back(contest_table_header(contest_width, use_color));

    const std::size_t max_rows = static_cast<std::size_t>(
        std::clamp(term_height - 17, 3, 8)
    );
    const std::size_t count = contests.size();
    const std::size_t rows_to_show = std::min(count, max_rows);
    for (std::size_t i = 0; i < rows_to_show; ++i) {
        rows.push_back(contest_table_row(
            contests[count - 1 - i],
            contest_width,
            false,
            use_color
        ));
    }
    if (contests.empty()) {
        rows.push_back(text("  No rated contests yet.") | dim);
    }

    return vbox(std::move(rows)) | flex;
}

Element render_rating_screen(
    UiState& ui,
    const Snapshot& snapshot,
    bool use_color
) {
    const auto term = Terminal::Size();
    const auto& contests = snapshot.result.contests;

    if (contests.empty()) {
        Elements rows;
        rows.push_back(text(snapshot.loading
            ? "Loading rating history..."
            : "No rated contests yet.") | dim);
        rows.push_back(text("Press r to refresh.") | dim);
        return vbox(std::move(rows)) | flex;
    }

    const auto stats = compute_rating_stats(contests);
    const int graph_height = std::clamp(term.dimy - 25, 5, 10);
    const int visible_rows = std::clamp(term.dimy - graph_height - 17, 3, 8);
    const int contest_width = contest_column_width(term.dimx);

    Elements graph_lines;
    graph_lines.push_back(hbox({
        text("\xE2\x80\xA2 ") | dim,
        text("Current ") | dim,
        text(std::to_string(stats.current_rating)) | bold,
        text("   Max ") | dim,
        text(std::to_string(stats.max_rating)) | bold,
        text("   Contests ") | dim,
        text(std::to_string(stats.contest_count)),
    }));

    RatingGraphOptions graph_options;
    graph_options.width = std::max(40, term.dimx - 4);
    graph_options.height = graph_height;
    graph_options.ascii = false;
    graph_options.color = false;

    for (const auto& line : render_rating_graph(contests, graph_options)) {
        Element graph_line = text(line);
        if (use_color) {
            graph_line = graph_line | ftxui::color(Color::CyanLight);
        }
        graph_lines.push_back(graph_line);
    }

    const int count = static_cast<int>(contests.size());
    ui.selected = std::clamp(ui.selected, 0, count - 1);
    if (ui.selected < ui.scroll) {
        ui.scroll = ui.selected;
    }
    if (ui.selected >= ui.scroll + visible_rows) {
        ui.scroll = ui.selected - visible_rows + 1;
    }
    ui.scroll = std::clamp(ui.scroll, 0, std::max(0, count - visible_rows));

    Elements rows;
    rows.push_back(vbox(std::move(graph_lines)));
    rows.push_back(text(" "));
    rows.push_back(contest_table_header(contest_width, use_color));

    const int end_row = std::min(count, ui.scroll + visible_rows);
    for (int row = ui.scroll; row < end_row; ++row) {
        const auto& contest = contests[static_cast<std::size_t>(count - 1 - row)];
        rows.push_back(contest_table_row(
            contest,
            contest_width,
            row == ui.selected,
            use_color
        ));
    }

    const auto& selected = contests[static_cast<std::size_t>(count - 1 - ui.selected)];
    rows.push_back(text(" "));
    rows.push_back(text(selected.contest_name) | bold);
    rows.push_back(hbox({
        text(format_contest_date(selected.update_time_seconds)) | dim,
        text("  \xC2\xB7  rank " + std::to_string(selected.rank)) | dim,
        text("  \xC2\xB7  " + std::to_string(selected.old_rating) + " \xE2\x86\x92 " +
             std::to_string(selected.new_rating) + " (" + format_delta(selected.delta()) + ")") | dim,
    }));

    return vbox(std::move(rows)) | flex;
}

Element render_tui(
    UiState& ui,
    const Snapshot& snapshot,
    const Config& cfg,
    const std::string& handle,
    bool use_color
) {
    const std::string rating_value = current_rating_text(snapshot, cfg.rating);
    const std::string sync_status = snapshot.loading
        ? "refreshing"
        : (snapshot.has_data && snapshot.result.stale ? "stale cache" : "");

    const auto tab_element = [&](const std::string& label, int index) {
        auto element = text(label);
        if (ui.tab == index) {
            element = element | bold;
            if (use_color) {
                element = element | ftxui::color(Color::CyanLight);
            }
        } else {
            element = element | dim;
        }
        return element;
    };

    Element title = text("cfrc") | bold;
    if (use_color) {
        title = title | ftxui::color(Color::CyanLight);
    }

    Elements header_parts;
    header_parts.push_back(title);
    header_parts.push_back(text("  "));
    header_parts.push_back(text(handle));
    header_parts.push_back(text("  \xC2\xB7  ") | dim);
    header_parts.push_back(text(rating_value) | bold);
    header_parts.push_back(filler());
    if (!sync_status.empty()) {
        header_parts.push_back(styled_text(
            sync_status,
            snapshot.loading ? Color::Yellow : Color::Yellow,
            use_color
        ));
    }

    const Element header = hbox(std::move(header_parts));
    const Element tabs = hbox({
        tab_element("Dashboard", kTabDashboard),
        text("   "),
        tab_element("Rating", kTabRating),
    });

    const Element footer = text(
        ui.tab == kTabRating
            ? "\xE2\x86\x91\xE2\x86\x93 select  \xC2\xB7  tab switch  \xC2\xB7  r refresh  \xC2\xB7  q quit"
            : "tab switch  \xC2\xB7  r refresh  \xC2\xB7  q quit"
    ) | dim;

    Element content = ui.tab == kTabDashboard
        ? render_dashboard(snapshot, cfg, handle, use_color)
        : render_rating_screen(ui, snapshot, use_color);

    return vbox({
        header,
        tabs,
        separatorLight() | dim,
        content | flex,
        footer,
    }) | borderEmpty;
}

void start_refresh(
    const std::shared_ptr<SharedData>& shared,
    const Config& cfg,
    const std::string& handle,
    ScreenInteractive* screen
) {
    {
        std::lock_guard<std::mutex> lock(shared->mutex);
        if (shared->loading) {
            return;
        }
        shared->loading = true;
        shared->error.clear();
    }

    if (shared->worker.joinable()) {
        shared->worker.join();
    }

    shared->worker = std::thread([shared, cfg, handle, screen]() {
        try {
            auto result = load_rating_history(cfg, handle, true);
            std::string sync_error;
            try {
                (void)sync_codeforces_data(cfg, handle, SyncOptions{true});
            } catch (const std::exception& err) {
                sync_error = err.what();
            }
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->result = std::move(result);
            shared->has_data = true;
            shared->error = std::move(sync_error);
            shared->loading = false;
        } catch (const std::exception& err) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->error = err.what();
            shared->loading = false;
        }

        if (!shared->exit_requested.load()) {
            screen->PostEvent(Event::Custom);
        }
    });
}

} // namespace

void run_tui(const GlobalOptions& global_opts, bool force_refresh) {
    const Config& cfg = global_opts.get_config();
    if (!cfg.handle || cfg.handle->empty()) {
        throw ConfigError(
            "No Codeforces handle configured. Run `cfrc init -u <handle>` first."
        );
    }
    const std::string handle = *cfg.handle;

    auto shared = std::make_shared<SharedData>();
    try {
        auto result = load_rating_history(cfg, handle, force_refresh);
        std::lock_guard<std::mutex> lock(shared->mutex);
        shared->result = std::move(result);
        shared->has_data = true;
    } catch (const std::exception& err) {
        std::lock_guard<std::mutex> lock(shared->mutex);
        shared->error = err.what();
    }

    UiState ui;
    ScreenInteractive screen = ScreenInteractive::Fullscreen();
    const bool use_color = !global_opts.no_color;

    auto renderer = Renderer([&]() {
        const auto snapshot = take_snapshot(shared);
        return render_tui(ui, snapshot, cfg, handle, use_color);
    });

    auto component = CatchEvent(renderer, [&](const Event& event) {
        if (event == Event::Character('q') || event == Event::Escape) {
            screen.Exit();
            return true;
        }
        if (event == Event::Character('r') || event == Event::Character('R')) {
            start_refresh(shared, cfg, handle, &screen);
            return true;
        }
        if (event == Event::Tab || event == Event::Character('l') || event == Event::ArrowRight) {
            ui.tab = (ui.tab + 1) % 2;
            return true;
        }
        if (event == Event::TabReverse || event == Event::Character('h') || event == Event::ArrowLeft) {
            ui.tab = (ui.tab + 1) % 2;
            return true;
        }
        if (event == Event::Character('1')) {
            ui.tab = kTabDashboard;
            return true;
        }
        if (event == Event::Character('2')) {
            ui.tab = kTabRating;
            return true;
        }

        if (ui.tab == kTabRating) {
            const int count = static_cast<int>(contest_count(shared));
            if (count <= 0) {
                return false;
            }
            if (event == Event::ArrowUp || event == Event::Character('k')) {
                ui.selected = std::max(0, ui.selected - 1);
                return true;
            }
            if (event == Event::ArrowDown || event == Event::Character('j')) {
                ui.selected = std::min(count - 1, ui.selected + 1);
                return true;
            }
            if (event == Event::Home) {
                ui.selected = 0;
                return true;
            }
            if (event == Event::End) {
                ui.selected = count - 1;
                return true;
            }
            if (event == Event::PageUp) {
                ui.selected = std::max(0, ui.selected - 8);
                return true;
            }
            if (event == Event::PageDown) {
                ui.selected = std::min(count - 1, ui.selected + 8);
                return true;
            }
        }

        return false;
    });

    const auto previous_level = spdlog::get_level();
    spdlog::set_level(spdlog::level::off);
    screen.Loop(component);
    shared->exit_requested.store(true);
    if (shared->worker.joinable()) {
        shared->worker.join();
    }
    spdlog::set_level(previous_level);
}

void setup_tui_command(CLI::App& app, const GlobalOptions& global_opts) {
    struct TuiOptions {
        bool refresh = false;
    };
    auto opts = std::make_shared<TuiOptions>();

    auto* sub = app.add_subcommand("tui", "Open the interactive terminal UI");
    sub->fallthrough();
    sub->add_flag("--refresh", opts->refresh, "Refresh data from Codeforces on startup");

    sub->callback([opts, &global_opts]() {
        run_tui(global_opts, opts->refresh);
    });
}

} // namespace cfrc
