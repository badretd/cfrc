#include "cfrc/ui/tui.hpp"

#include "cfrc/domain/feedback.hpp"
#include "cfrc/domain/preferences.hpp"
#include "cfrc/domain/recommendation.hpp"
#include "cfrc/infra/cache.hpp"
#include "cfrc/services/feedback_service.hpp"
#include "cfrc/services/rating_service.hpp"
#include "cfrc/services/recommendation_service.hpp"
#include "cfrc/ui/browser.hpp"
#include "cfrc/ui/chart.hpp"
#include "cfrc/ui/format.hpp"
#include "cfrc/ui/tui_model.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/terminal.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace cfrc {

namespace {

using namespace ftxui;

struct SharedData {
    std::mutex mutex;
    RatingHistoryResult result;
    RecommendationResult recommendation_result;
    std::string error;
    std::string recommendation_error;
    bool loading = false;
    bool recommendation_loading = false;
    bool has_data = false;
    bool recommendations_loaded = false;
    bool worker_active = false;
    std::thread worker;
    std::atomic<bool> exit_requested{false};
};

struct UiState {
    int tab = ui::kTuiTabDashboard;
    ui::TuiListState rating_list;
    ui::TuiListState recommendation_list;
    std::string status;
    std::chrono::steady_clock::time_point status_until{};
    bool status_is_refreshing = false;
};

struct StatusTimer {
    std::mutex mutex;
    std::condition_variable_any cv;
    std::chrono::steady_clock::time_point deadline{};
    bool has_deadline = false;
    std::uint64_t revision = 0;
};

void clear_status(UiState& state, StatusTimer& timer) {
    if (state.status.empty() && !state.status_is_refreshing) {
        return;
    }
    state.status.clear();
    state.status_is_refreshing = false;
    state.status_until = {};
    {
        std::lock_guard<std::mutex> lock(timer.mutex);
        timer.has_deadline = false;
        ++timer.revision;
        timer.cv.notify_all();
    }
}

void set_transient_status(
    UiState& state,
    StatusTimer& timer,
    std::string message,
    std::chrono::milliseconds duration = std::chrono::milliseconds(3000)
) {
    state.status = std::move(message);
    state.status_is_refreshing = false;
    state.status_until = std::chrono::steady_clock::now() + duration;
    {
        std::lock_guard<std::mutex> lock(timer.mutex);
        timer.deadline = state.status_until;
        timer.has_deadline = true;
        ++timer.revision;
        timer.cv.notify_all();
    }
}

void set_refresh_status(UiState& state, StatusTimer& timer, std::string message) {
    state.status = std::move(message);
    state.status_is_refreshing = true;
    state.status_until = {};
    {
        std::lock_guard<std::mutex> lock(timer.mutex);
        timer.has_deadline = false;
        ++timer.revision;
        timer.cv.notify_all();
    }
}

struct Snapshot {
    RatingHistoryResult result;
    RecommendationResult recommendations;
    std::string error;
    std::string recommendation_error;
    bool loading = false;
    bool recommendation_loading = false;
    bool has_data = false;
    bool recommendations_loaded = false;
};

Snapshot take_snapshot(const std::shared_ptr<SharedData>& shared) {
    std::lock_guard<std::mutex> lock(shared->mutex);
    return Snapshot{
        shared->result,
        shared->recommendation_result,
        shared->error,
        shared->recommendation_error,
        shared->loading,
        shared->recommendation_loading,
        shared->has_data,
        shared->recommendations_loaded,
    };
}

std::size_t contest_count(const std::shared_ptr<SharedData>& shared) {
    std::lock_guard<std::mutex> lock(shared->mutex);
    return shared->result.contests.size();
}

std::size_t recommendation_count(const std::shared_ptr<SharedData>& shared) {
    std::lock_guard<std::mutex> lock(shared->mutex);
    return shared->recommendation_result.recommendations.size();
}

std::optional<Problem> selected_recommendation_problem(
    const std::shared_ptr<SharedData>& shared,
    int index
) {
    std::lock_guard<std::mutex> lock(shared->mutex);
    const auto& recommendations = shared->recommendation_result.recommendations;
    if (index < 0 || index >= static_cast<int>(recommendations.size())) {
        return std::nullopt;
    }
    return recommendations[static_cast<std::size_t>(index)].problem;
}

void remove_recommendation_at(const std::shared_ptr<SharedData>& shared, int index) {
    std::lock_guard<std::mutex> lock(shared->mutex);
    auto& recommendations = shared->recommendation_result.recommendations;
    if (index >= 0 && index < static_cast<int>(recommendations.size())) {
        recommendations.erase(recommendations.begin() + index);
    }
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

int recommendation_name_width(int terminal_columns) {
    const int available = std::max(50, terminal_columns - 2);
    return std::clamp(available - 32, 18, 48);
}

int rating_visible_rows() {
    const auto term = Terminal::Size();
    const int graph_height = std::clamp(term.dimy - 25, 5, 10);
    return std::clamp(term.dimy - graph_height - 17, 3, 8);
}

int recommendation_visible_rows() {
    const auto term = Terminal::Size();
    return std::clamp(term.dimy - 19, 3, 8);
}

Element contest_table_header(int contest_width) {
    return text(
        "  " +
        ui::pad_right("Date", 10) + "  " +
        ui::pad_right("Contest", static_cast<std::size_t>(contest_width)) + "  " +
        ui::pad_left("Rank", 5) + "  " +
        ui::pad_left("Delta", 6) + "  " +
        ui::pad_left("Rating", 6)
    ) | dim;
}

Element contest_table_row(
    const RatingChange& contest,
    int contest_width,
    bool selected,
    bool use_color
) {
    const std::string marker = selected ? "\xE2\x80\xBA " : "  "; // "› "
    Element marker_element = selected ? accent_text(marker, use_color) : text(marker);

    Element name = text(ui::pad_right(
        ui::truncate_text(contest.contest_name, static_cast<std::size_t>(contest_width)),
        static_cast<std::size_t>(contest_width)
    ));
    if (selected) {
        name = name | bold;
    }

    const std::string delta_text = ui::pad_left(ui::format_delta(contest.delta()), 6);
    Element delta = text(delta_text);
    if (use_color && contest.delta() != 0) {
        delta = delta | ftxui::color(contest.delta() > 0 ? Color::Green : Color::Red);
    }

    Element row = hbox({
        marker_element,
        text(ui::pad_right(format_contest_date(contest.update_time_seconds), 10)),
        text("  "),
        name,
        text("  "),
        text(ui::pad_left(std::to_string(contest.rank), 5)),
        text("  "),
        delta,
        text("  "),
        text(ui::pad_left(std::to_string(contest.new_rating), 6)),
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
            styled_text(ui::format_delta(contests.empty() ? 0 : stats.best_delta),
                        Color::Green, use_color),
            text("  \xC2\xB7  ") | dim,
            styled_text(ui::format_delta(contests.empty() ? 0 : stats.worst_delta),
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
    rows.push_back(contest_table_header(contest_width));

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
    UiState& state,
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
    const int visible_rows = rating_visible_rows();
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
    ui::clamp_list(state.rating_list, contests.size(), visible_rows);

    Elements rows;
    rows.push_back(vbox(std::move(graph_lines)));
    rows.push_back(text(" "));
    rows.push_back(contest_table_header(contest_width));

    const int end_row = std::min(count, state.rating_list.scroll + visible_rows);
    for (int row = state.rating_list.scroll; row < end_row; ++row) {
        const auto& contest = contests[static_cast<std::size_t>(count - 1 - row)];
        rows.push_back(contest_table_row(
            contest,
            contest_width,
            row == state.rating_list.selected,
            use_color
        ));
    }

    const auto& selected = contests[static_cast<std::size_t>(count - 1 - state.rating_list.selected)];
    rows.push_back(text(" "));
    rows.push_back(text(selected.contest_name) | bold);
    rows.push_back(hbox({
        text(format_contest_date(selected.update_time_seconds)) | dim,
        text("  \xC2\xB7  rank " + std::to_string(selected.rank)) | dim,
        text("  \xC2\xB7  " + std::to_string(selected.old_rating) + " \xE2\x86\x92 " +
             std::to_string(selected.new_rating) + " (" + ui::format_delta(selected.delta()) + ")") | dim,
    }));

    return vbox(std::move(rows)) | flex;
}

std::string preference_summary(const Config& cfg) {
    std::string summary = "limit " + std::to_string(cfg.preferences.default_limit) +
        "  \xC2\xB7  target " +
        std::to_string(static_cast<int>(std::lround(cfg.preferences.target_solve_probability * 100.0))) +
        "%";
    if (cfg.preferences.min_rating) {
        summary += "  \xC2\xB7  min " + std::to_string(*cfg.preferences.min_rating);
    }
    if (cfg.preferences.max_rating) {
        summary += "  \xC2\xB7  max " + std::to_string(*cfg.preferences.max_rating);
    }
    if (cfg.preferences.allow_recently_attempted) {
        summary += "  \xC2\xB7  allow attempted";
    }
    if (!cfg.preferences.include_tags.empty()) {
        summary += "  \xC2\xB7  include:";
        for (const auto& tag : cfg.preferences.include_tags) {
            summary += " " + tag;
        }
    }
    if (!cfg.preferences.exclude_tags.empty()) {
        summary += "  \xC2\xB7  exclude:";
        for (const auto& tag : cfg.preferences.exclude_tags) {
            summary += " " + tag;
        }
    }
    return summary;
}

Element render_recommendations_screen(
    UiState& state,
    const Snapshot& snapshot,
    const Config& cfg,
    bool use_color
) {
    const int term_width = Terminal::Size().dimx;

    if (!snapshot.recommendations_loaded) {
        Elements rows;
        if (!snapshot.recommendation_error.empty()) {
            rows.push_back(styled_text("! " + snapshot.recommendation_error, Color::Yellow, use_color));
            rows.push_back(text("Press r to retry.") | dim);
        } else if (snapshot.recommendation_loading) {
            rows.push_back(text("Generating recommendations...") | dim);
        } else {
            rows.push_back(text("Recommendations are not loaded yet.") | dim);
            rows.push_back(text("Switch away and back or press r to load.") | dim);
        }
        return vbox(std::move(rows)) | flex;
    }

    const auto& result = snapshot.recommendations;
    const auto& recommendations = result.recommendations;
    const int name_width = recommendation_name_width(term_width);
    const int visible_rows = recommendation_visible_rows();

    Elements rows;
    rows.push_back(hbox({
        text("\xE2\x80\xA2 ") | dim,
        text("Rating ") | dim,
        text(std::to_string(result.profile.rating)) | bold,
        text("   Solved ") | dim,
        text(std::to_string(result.profile.solved_count)) | bold,
        text("   Shown ") | dim,
        text(std::to_string(recommendations.size())),
    }));
    rows.push_back(text(preference_summary(cfg)) | dim);

    if (!snapshot.recommendation_error.empty()) {
        rows.push_back(styled_text("! " + snapshot.recommendation_error, Color::Yellow, use_color));
    }

    if (recommendations.empty()) {
        rows.push_back(text(" "));
        rows.push_back(text("No matching problems found.") | dim);
        rows.push_back(text("Try widening filters or clearing feedback.") | dim);
        return vbox(std::move(rows)) | flex;
    }

    ui::clamp_list(state.recommendation_list, recommendations.size(), visible_rows);

    rows.push_back(text(" "));
    rows.push_back(text(
        "  " + ui::pad_left("#", 2) + "  " +
        ui::pad_right("ID", 8) + "  " +
        ui::pad_right("Name", static_cast<std::size_t>(name_width)) + "  " +
        ui::pad_left("Rating", 6) + "  " +
        ui::pad_left("Solve", 5)
    ) | dim);

    const int count = static_cast<int>(recommendations.size());
    const int end_row = std::min(count, state.recommendation_list.scroll + visible_rows);
    for (int row = state.recommendation_list.scroll; row < end_row; ++row) {
        const auto& rec = recommendations[static_cast<std::size_t>(row)];
        const bool selected = row == state.recommendation_list.selected;
        const std::string marker = selected ? "\xE2\x80\xBA " : "  ";
        Element marker_element = selected ? accent_text(marker, use_color) : text(marker);

        const std::string problem_id = std::to_string(rec.problem.contest_id) + rec.problem.index;
        const std::string rating_text = rec.problem.rating
            ? std::to_string(*rec.problem.rating)
            : "-";
        const std::string solve_text =
            std::to_string(static_cast<int>(std::lround(rec.predicted_solve_probability * 100.0))) +
            "%";
        Element name_element = text(ui::pad_right(
            ui::truncate_text(rec.problem.name, static_cast<std::size_t>(name_width)),
            static_cast<std::size_t>(name_width)
        ));
        if (selected) {
            name_element = name_element | bold;
        }

        Element line = hbox({
            marker_element,
            text(ui::pad_left(std::to_string(row + 1), 2)),
            text("  "),
            text(ui::pad_right(problem_id, 8)),
            text("  "),
            name_element,
            text("  "),
            text(ui::pad_left(rating_text, 6)),
            text("  "),
            text(ui::pad_left(solve_text, 5)),
        });
        if (selected) {
            line = line | bold;
        }
        rows.push_back(line);
    }

    const auto& selected = recommendations[static_cast<std::size_t>(state.recommendation_list.selected)];
    const std::string selected_id = std::to_string(selected.problem.contest_id) + selected.problem.index;
    const std::string selected_rating = selected.problem.rating
        ? std::to_string(*selected.problem.rating)
        : "-";
    const std::string selected_solve =
        std::to_string(static_cast<int>(std::lround(selected.predicted_solve_probability * 100.0))) + "%";

    rows.push_back(text(" "));
    rows.push_back(text(selected.problem.name) | bold);
    rows.push_back(hbox({
        text(selected_id + "  \xC2\xB7  rating " + selected_rating) | dim,
        text("  \xC2\xB7  predicted solve ~" + selected_solve) | dim,
        text("  \xC2\xB7  score " + std::to_string(selected.score).substr(0, 4)) | dim,
    }));
    if (!selected.problem.tags.empty()) {
        std::string tags;
        for (std::size_t i = 0; i < selected.problem.tags.size(); ++i) {
            if (i > 0) {
                tags += ", ";
            }
            tags += selected.problem.tags[i];
        }
        rows.push_back(text(tags) | dim);
    }
    const std::size_t reason_count = std::min<std::size_t>(3, selected.reasons.size());
    for (std::size_t i = 0; i < reason_count; ++i) {
        rows.push_back(text("- " + selected.reasons[i]) | dim);
    }

    return vbox(std::move(rows)) | flex;
}

Element render_tui(
    UiState& state,
    const Snapshot& snapshot,
    const Config& cfg,
    const std::string& handle,
    bool use_color
) {
    const std::string rating_value = current_rating_text(snapshot, cfg.rating);
    const std::string sync_status = (snapshot.loading || snapshot.recommendation_loading)
        ? "refreshing"
        : ((snapshot.has_data && snapshot.result.stale) ? "stale cache" : "");

    const auto tab_element = [&](const std::string& label, int index) {
        auto element = text(label);
        if (state.tab == index) {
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
        header_parts.push_back(styled_text(sync_status, Color::Yellow, use_color));
    }

    const Element header = hbox(std::move(header_parts));
    const Element tabs = hbox({
        tab_element("Dashboard", ui::kTuiTabDashboard),
        text("   "),
        tab_element("Rating", ui::kTuiTabRating),
        text("   "),
        tab_element("Recommendations", ui::kTuiTabRecommendations),
    });

    std::string footer_hint;
    if (state.tab == ui::kTuiTabRating) {
        footer_hint =
            "\xE2\x86\x91\xE2\x86\x93 select  \xC2\xB7  Tab switch  \xC2\xB7  r refresh  \xC2\xB7  q quit";
    } else if (state.tab == ui::kTuiTabRecommendations) {
        footer_hint =
            "\xE2\x86\x91\xE2\x86\x93 select  \xC2\xB7  o open  \xC2\xB7  s submit  \xC2\xB7  "
            "k/e/h/i  \xC2\xB7  Tab  \xC2\xB7  r refresh  \xC2\xB7  q quit";
    } else {
        footer_hint = "Tab switch  \xC2\xB7  r refresh  \xC2\xB7  q quit";
    }
    const Element footer = text(state.status.empty() ? footer_hint : state.status) | dim;

    Element content;
    if (state.tab == ui::kTuiTabDashboard) {
        content = render_dashboard(snapshot, cfg, handle, use_color);
    } else if (state.tab == ui::kTuiTabRating) {
        content = render_rating_screen(state, snapshot, use_color);
    } else {
        content = render_recommendations_screen(state, snapshot, cfg, use_color);
    }

    return vbox({
        header,
        tabs,
        separatorLight() | dim,
        content | flex,
        footer,
    }) | borderEmpty;
}

void start_recommendation_load(
    const std::shared_ptr<SharedData>& shared,
    const Config& cfg,
    const std::string& handle,
    bool force_refresh,
    ScreenInteractive* screen
) {
    if (shared->exit_requested.load()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(shared->mutex);
        if (shared->worker_active) {
            return;
        }
        shared->worker_active = true;
        shared->recommendation_loading = true;
        shared->recommendation_error.clear();
    }

    if (shared->worker.joinable()) {
        shared->worker.join();
    }

    shared->worker = std::thread([shared, cfg, handle, force_refresh, screen]() {
        try {
            RecommendationRequest request;
            request.refresh = force_refresh;
            auto result = generate_recommendations(cfg, handle, request);
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->recommendation_result = std::move(result);
            shared->recommendations_loaded = true;
            shared->recommendation_loading = false;
            shared->worker_active = false;
        } catch (const std::exception& err) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->recommendation_error = err.what();
            shared->recommendation_loading = false;
            shared->worker_active = false;
        }
        if (!shared->exit_requested.load()) {
            screen->PostEvent(Event::Custom);
        }
    });
}

bool start_full_refresh(
    const std::shared_ptr<SharedData>& shared,
    const Config& cfg,
    const std::string& handle,
    ScreenInteractive* screen
) {
    if (shared->exit_requested.load()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(shared->mutex);
        if (shared->worker_active) {
            return false;
        }
        shared->worker_active = true;
        shared->loading = true;
        shared->recommendation_loading = true;
        shared->error.clear();
        shared->recommendation_error.clear();
    }

    if (shared->worker.joinable()) {
        shared->worker.join();
    }

    shared->worker = std::thread([shared, cfg, handle, screen]() {
        RatingHistoryResult rating;
        std::string rating_error;
        std::string recommendation_error;
        std::optional<RecommendationResult> recommendation;

        try {
            rating = load_rating_history(cfg, handle, true);
        } catch (const std::exception& err) {
            rating_error = err.what();
        }

        try {
            (void)sync_codeforces_data(cfg, handle, SyncOptions{true});
        } catch (const std::exception& err) {
            if (recommendation_error.empty()) {
                recommendation_error = err.what();
            }
        }

        try {
            RecommendationRequest request;
            request.refresh = false;
            recommendation = generate_recommendations(cfg, handle, request);
        } catch (const std::exception& err) {
            recommendation_error = err.what();
        }

        {
            std::lock_guard<std::mutex> lock(shared->mutex);
            if (rating_error.empty()) {
                shared->result = std::move(rating);
                shared->has_data = true;
                shared->error.clear();
            } else {
                shared->error = rating_error;
            }

            if (recommendation) {
                shared->recommendation_result = std::move(*recommendation);
                shared->recommendations_loaded = true;
                shared->recommendation_error.clear();
            } else if (!recommendation_error.empty()) {
                shared->recommendation_error = recommendation_error;
            }

            shared->loading = false;
            shared->recommendation_loading = false;
            shared->worker_active = false;
        }
        if (!shared->exit_requested.load()) {
            screen->PostEvent(Event::Custom);
        }
    });

    return true;
}

void apply_feedback_action(
    const std::shared_ptr<SharedData>& shared,
    UiState& state,
    StatusTimer& status_timer,
    const std::string& handle,
    FeedbackKind kind
) {
    const auto problem = selected_recommendation_problem(shared, state.recommendation_list.selected);
    if (!problem) {
        return;
    }
    try {
        submit_feedback(handle, problem->contest_id, problem->index, kind);
        remove_recommendation_at(shared, state.recommendation_list.selected);
        ui::clamp_list(
            state.recommendation_list,
            recommendation_count(shared),
            recommendation_visible_rows()
        );
        set_transient_status(state, status_timer, "Feedback recorded: " + feedback_to_string(kind));
    } catch (const std::exception& err) {
        set_transient_status(state, status_timer, std::string("Feedback failed: ") + err.what());
    }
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

    UiState state;
    StatusTimer status_timer;
    ScreenInteractive screen = ScreenInteractive::Fullscreen();
    const bool use_color = !global_opts.no_color;

    std::jthread status_timer_thread([&](std::stop_token stop) {
        std::uint64_t processed_revision = 0;
        while (!stop.stop_requested()) {
            std::unique_lock<std::mutex> lock(status_timer.mutex);
            status_timer.cv.wait(lock, stop, [&]() {
                return status_timer.has_deadline && status_timer.revision != processed_revision;
            });
            if (stop.stop_requested()) {
                break;
            }
            processed_revision = status_timer.revision;
            const auto deadline = status_timer.deadline;
            const auto revision = status_timer.revision;
            status_timer.cv.wait_until(lock, stop, deadline, [&]() {
                return status_timer.revision != revision;
            });
            if (stop.stop_requested()) {
                break;
            }
            if (status_timer.revision != revision) {
                continue;
            }
            lock.unlock();
            screen.PostEvent(Event::Custom);
        }
    });

    auto renderer = Renderer([&]() {
        const auto snapshot = take_snapshot(shared);
        return render_tui(state, snapshot, cfg, handle, use_color);
    });

    auto activate_tab = [&](int tab) {
        state.tab = tab;
        clear_status(state, status_timer);
        if (state.tab != ui::kTuiTabRecommendations) {
            return;
        }
        bool should_load = false;
        {
            std::lock_guard<std::mutex> lock(shared->mutex);
            should_load = !shared->recommendations_loaded &&
                !shared->recommendation_loading &&
                !shared->worker_active;
        }
        if (should_load) {
            start_recommendation_load(shared, cfg, handle, force_refresh, &screen);
        }
    };

    auto component = CatchEvent(renderer, [&](const Event& event) {
        if (!state.status.empty() && !state.status_is_refreshing &&
            state.status_until != std::chrono::steady_clock::time_point{} &&
            std::chrono::steady_clock::now() >= state.status_until) {
            clear_status(state, status_timer);
        }
        if (event == Event::Custom) {
            bool busy = false;
            {
                std::lock_guard<std::mutex> lock(shared->mutex);
                busy = shared->worker_active || shared->loading || shared->recommendation_loading;
            }
            if (!busy && state.status_is_refreshing) {
                clear_status(state, status_timer);
            }
            return false;
        }
        if (!state.status.empty() && !state.status_is_refreshing) {
            clear_status(state, status_timer);
        }
        if (event == Event::Character('q') || event == Event::Escape) {
            screen.Exit();
            return true;
        }
        if (event == Event::Character('r') || event == Event::Character('R')) {
            if (start_full_refresh(shared, cfg, handle, &screen)) {
                set_refresh_status(state, status_timer, "Refreshing data...");
            } else {
                set_transient_status(state, status_timer, "Already refreshing...");
            }
            return true;
        }
        if (event == Event::Tab || event == Event::ArrowRight) {
            activate_tab(ui::next_tab(state.tab, 1));
            return true;
        }
        if (event == Event::TabReverse || event == Event::ArrowLeft) {
            activate_tab(ui::next_tab(state.tab, -1));
            return true;
        }
        if (event == Event::Character('1')) {
            activate_tab(ui::kTuiTabDashboard);
            return true;
        }
        if (event == Event::Character('2')) {
            activate_tab(ui::kTuiTabRating);
            return true;
        }
        if (event == Event::Character('3')) {
            activate_tab(ui::kTuiTabRecommendations);
            return true;
        }

        if (state.tab == ui::kTuiTabRating) {
            const std::size_t count = contest_count(shared);
            if (count == 0) {
                return false;
            }
            const int visible = rating_visible_rows();
            if (event == Event::ArrowUp || event == Event::Character('k')) {
                ui::move_list(state.rating_list, count, visible, -1);
                return true;
            }
            if (event == Event::ArrowDown || event == Event::Character('j')) {
                ui::move_list(state.rating_list, count, visible, 1);
                return true;
            }
            if (event == Event::Home) {
                state.rating_list.selected = 0;
                ui::clamp_list(state.rating_list, count, visible);
                return true;
            }
            if (event == Event::End) {
                state.rating_list.selected = static_cast<int>(count) - 1;
                ui::clamp_list(state.rating_list, count, visible);
                return true;
            }
            if (event == Event::PageUp) {
                ui::move_list(state.rating_list, count, visible, -8);
                return true;
            }
            if (event == Event::PageDown) {
                ui::move_list(state.rating_list, count, visible, 8);
                return true;
            }
            return false;
        }

        if (state.tab == ui::kTuiTabRecommendations) {
            const std::size_t count = recommendation_count(shared);
            const int visible = recommendation_visible_rows();
            if (event == Event::ArrowUp) {
                ui::move_list(state.recommendation_list, count, visible, -1);
                return true;
            }
            if (event == Event::ArrowDown) {
                ui::move_list(state.recommendation_list, count, visible, 1);
                return true;
            }
            if (event == Event::Home) {
                state.recommendation_list.selected = 0;
                ui::clamp_list(state.recommendation_list, count, visible);
                return true;
            }
            if (event == Event::End) {
                state.recommendation_list.selected = static_cast<int>(count) - 1;
                ui::clamp_list(state.recommendation_list, count, visible);
                return true;
            }
            if (event == Event::PageUp) {
                ui::move_list(state.recommendation_list, count, visible, -8);
                return true;
            }
            if (event == Event::PageDown) {
                ui::move_list(state.recommendation_list, count, visible, 8);
                return true;
            }
            if (event == Event::Character('o') || event == Event::Character('O')) {
                const auto problem = selected_recommendation_problem(
                    shared,
                    state.recommendation_list.selected
                );
                if (problem) {
                    const bool opened = ui::open_in_browser(ui::problem_url(*problem));
                    set_transient_status(
                        state,
                        status_timer,
                        opened
                            ? "Opened problem in browser"
                            : "Could not open browser"
                    );
                }
                return true;
            }
            if (event == Event::Character('s') || event == Event::Character('S')) {
                const auto problem = selected_recommendation_problem(
                    shared,
                    state.recommendation_list.selected
                );
                if (problem) {
                    const bool opened = ui::open_in_browser(ui::submit_url(*problem));
                    set_transient_status(
                        state,
                        status_timer,
                        opened
                            ? "Opened submit page in browser"
                            : "Could not open browser"
                    );
                }
                return true;
            }
            if (event == Event::Character('k') || event == Event::Character('x')) {
                apply_feedback_action(shared, state, status_timer, handle, FeedbackKind::Skip);
                return true;
            }
            if (event == Event::Character('e')) {
                apply_feedback_action(shared, state, status_timer, handle, FeedbackKind::TooEasy);
                return true;
            }
            if (event == Event::Character('h')) {
                apply_feedback_action(shared, state, status_timer, handle, FeedbackKind::TooHard);
                return true;
            }
            if (event == Event::Character('i')) {
                apply_feedback_action(shared, state, status_timer, handle, FeedbackKind::Interested);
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
    status_timer_thread.request_stop();
    {
        std::lock_guard<std::mutex> lock(status_timer.mutex);
        status_timer.cv.notify_all();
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
