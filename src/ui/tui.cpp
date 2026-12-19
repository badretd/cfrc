// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/ui/tui.hpp"

#include "cfrc/domain/feedback.hpp"
#include "cfrc/domain/preferences.hpp"
#include "cfrc/domain/recommendation.hpp"
#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/infra/database.hpp"
#include "cfrc/services/feedback_service.hpp"
#include "cfrc/services/preferences_service.hpp"
#include "cfrc/services/rating_service.hpp"
#include "cfrc/services/recommendation_service.hpp"
#include "cfrc/services/session_service.hpp"
#include "cfrc/services/sync_service.hpp"
#include "cfrc/ui/browser.hpp"
#include "cfrc/ui/chart.hpp"
#include "cfrc/ui/format.hpp"
#include "cfrc/ui/session_chart.hpp"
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
#include <iomanip>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cfrc {

namespace {

using namespace ftxui;

struct CatalogData {
    std::vector<Problem> problems;
    std::vector<Submission> submissions;
    std::unordered_set<std::string> solved_keys;
    std::unordered_map<std::string, int> attempt_counts;
    std::unordered_map<std::string, std::size_t> problem_index;
    std::vector<ui::TopicStat> topic_stats;
};

struct SharedData {
    std::mutex mutex;
    RatingHistoryResult result;
    RecommendationResult recommendation_result;
    std::shared_ptr<const CatalogData> catalog = std::make_shared<CatalogData>();
    std::string error;
    std::string recommendation_error;
    std::string catalog_error;
    bool loading = false;
    bool recommendation_loading = false;
    bool catalog_loading = false;
    bool has_data = false;
    bool recommendations_loaded = false;
    bool catalog_loaded = false;
    bool worker_active = false;
    std::thread worker;
    std::atomic<bool> exit_requested{false};
};

enum class SessionModal {
    None,
    StopRetention,
    SaveRetention,
    DeleteConfirm,
    SegmentReview,
};

struct SessionUiState {
    std::optional<SessionDetails> active;
    std::vector<SessionDetails> history;
    std::string error;
    bool history_loaded = false;
    std::string review_id;
    ui::TuiListState history_list;
    ui::TuiListState snapshot_list;
    SessionModal modal = SessionModal::None;
    int modal_index = 0;
    std::string modal_target_id;
    bool start_prompt = false;
    std::optional<Problem> start_problem;
    std::string start_path;
    bool snapshot_view_open = false;
    bool snapshot_diff = false;
    int snapshot_index = -1;
    std::string snapshot_title;
    std::vector<std::string> snapshot_lines;
    int snapshot_scroll = 0;
};

struct UiState {
    int tab = ui::kTuiTabDashboard;
    ui::TuiListState rating_list;
    ui::TuiListState recommendation_list;
    ui::TuiListState problems_list;
    ui::TuiListState submissions_list;
    ui::TuiListState settings_list;
    ui::ProblemFilter problem_filter = ui::ProblemFilter::All;
    ui::SubmissionFilter submission_filter = ui::SubmissionFilter::All;
    std::string problem_query;
    bool problem_search_active = false;
    bool settings_edit_active = false;
    std::string settings_edit_buffer;
    bool show_help = false;
    SessionUiState session;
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
    std::shared_ptr<const CatalogData> catalog = std::make_shared<CatalogData>();
    std::string error;
    std::string recommendation_error;
    std::string catalog_error;
    bool loading = false;
    bool recommendation_loading = false;
    bool catalog_loading = false;
    bool has_data = false;
    bool recommendations_loaded = false;
    bool catalog_loaded = false;
};

Snapshot take_snapshot(const std::shared_ptr<SharedData>& shared) {
    std::lock_guard<std::mutex> lock(shared->mutex);
    Snapshot snapshot;
    snapshot.result = shared->result;
    snapshot.recommendations = shared->recommendation_result;
    snapshot.catalog = shared->catalog;
    snapshot.error = shared->error;
    snapshot.recommendation_error = shared->recommendation_error;
    snapshot.catalog_error = shared->catalog_error;
    snapshot.loading = shared->loading;
    snapshot.recommendation_loading = shared->recommendation_loading;
    snapshot.catalog_loading = shared->catalog_loading;
    snapshot.has_data = shared->has_data;
    snapshot.recommendations_loaded = shared->recommendations_loaded;
    snapshot.catalog_loaded = shared->catalog_loaded;
    return snapshot;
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

int problem_name_width(int terminal_columns) {
    const int available = std::max(50, terminal_columns - 2);
    return std::clamp(available - 33, 16, 46);
}

int submission_name_width(int terminal_columns) {
    const int available = std::max(50, terminal_columns - 2);
    return std::clamp(available - 42, 16, 46);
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

int problems_visible_rows() {
    const auto term = Terminal::Size();
    return std::clamp(term.dimy - 16, 3, 12);
}

int submissions_visible_rows() {
    const auto term = Terminal::Size();
    return std::clamp(term.dimy - 17, 3, 10);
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
    if (snapshot.recommendations_loaded) {
        rows.push_back(overview_row(
            "Recs",
            text(std::to_string(snapshot.recommendations.recommendations.size()) + " ready")
        ));
    }
    if (snapshot.catalog_loaded) {
        rows.push_back(overview_row(
            "Catalog",
            text(
                std::to_string(snapshot.catalog->problems.size()) + " problems  \xC2\xB7  " +
                std::to_string(snapshot.catalog->submissions.size()) + " submissions"
            )
        ));
    }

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
        std::clamp(term_height - 19, 2, 8)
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
        if (cfg.preferences.hide_tags) {
            rows.push_back(text("tags hidden") | dim);
        } else {
            std::string tags;
            for (std::size_t i = 0; i < selected.problem.tags.size(); ++i) {
                if (i > 0) {
                    tags += ", ";
                }
                tags += selected.problem.tags[i];
            }
            rows.push_back(text(tags) | dim);
        }
    }
    const auto reasons = cfg.preferences.hide_tags
        ? ui::redact_tag_reasons(selected.reasons, selected.problem.tags)
        : selected.reasons;
    const std::size_t reason_count = std::min<std::size_t>(3, reasons.size());
    for (std::size_t i = 0; i < reason_count; ++i) {
        rows.push_back(text("- " + reasons[i]) | dim);
    }

    return vbox(std::move(rows)) | flex;
}

Element render_problems_screen(
    UiState& state,
    const Snapshot& snapshot,
    bool hide_tags,
    bool use_color
) {
    const int term_width = Terminal::Size().dimx;

    if (!snapshot.catalog_loaded) {
        Elements rows;
        if (!snapshot.catalog_error.empty()) {
            rows.push_back(styled_text("! " + snapshot.catalog_error, Color::Yellow, use_color));
            rows.push_back(text("Press r to retry.") | dim);
        } else if (snapshot.catalog_loading) {
            rows.push_back(text("Loading problem catalog...") | dim);
        } else {
            rows.push_back(text("Problem catalog is not loaded yet.") | dim);
            rows.push_back(text("Switch away and back or press r to load.") | dim);
        }
        return vbox(std::move(rows)) | flex;
    }

    const auto& catalog = *snapshot.catalog;
    const auto matches = ui::filter_problems(
        catalog.problems,
        catalog.solved_keys,
        catalog.attempt_counts,
        state.problem_filter,
        state.problem_query
    );
    const int name_width = problem_name_width(term_width);
    const int visible_rows = problems_visible_rows();

    Elements rows;
    std::string summary = "\xE2\x80\xA2 " + std::to_string(catalog.problems.size()) +
        " problems  \xC2\xB7  filter: " + ui::problem_filter_name(state.problem_filter) +
        "  \xC2\xB7  shown " + std::to_string(matches.size());
    if (!state.problem_query.empty() || state.problem_search_active) {
        summary += "  \xC2\xB7  search: " + state.problem_query +
            (state.problem_search_active ? "_" : "");
    }
    rows.push_back(
        state.problem_search_active
            ? accent_text(summary, use_color)
            : text(summary) | dim
    );
    rows.push_back(text(" "));

    if (matches.empty()) {
        rows.push_back(text("No problems match the current filter.") | dim);
        return vbox(std::move(rows)) | flex;
    }

    ui::clamp_list(state.problems_list, matches.size(), visible_rows);
    rows.push_back(text(
        "  " + ui::pad_left("#", 2) + "  " +
        ui::pad_right("ID", 8) + "  " +
        ui::pad_right("Name", static_cast<std::size_t>(name_width)) + "  " +
        ui::pad_left("Rating", 6) + "  " +
        ui::pad_left("State", 7)
    ) | dim);

    const int count = static_cast<int>(matches.size());
    const int end_row = std::min(count, state.problems_list.scroll + visible_rows);
    for (int row = state.problems_list.scroll; row < end_row; ++row) {
        const auto& problem = catalog.problems[matches[static_cast<std::size_t>(row)]];
        const bool selected = row == state.problems_list.selected;
        const std::string marker = selected ? "\xE2\x80\xBA " : "  ";
        Element marker_element = selected ? accent_text(marker, use_color) : text(marker);
        const std::string problem_id = std::to_string(problem.contest_id) + problem.index;
        const std::string rating_text = problem.rating ? std::to_string(*problem.rating) : "-";

        const bool solved = catalog.solved_keys.contains(problem.key());
        const bool attempted = catalog.attempt_counts.contains(problem.key());
        std::string state_text = "-";
        Color state_color = Color::GrayLight;
        if (solved) {
            state_text = "solved";
            state_color = Color::Green;
        } else if (attempted) {
            state_text = "tried";
            state_color = Color::Yellow;
        }

        Element name_element = text(ui::pad_right(
            ui::truncate_text(problem.name, static_cast<std::size_t>(name_width)),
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
            styled_text(ui::pad_left(state_text, 7), state_color, use_color),
        });
        if (selected) {
            line = line | bold;
        }
        rows.push_back(line);
    }

    const auto& selected = catalog.problems[matches[static_cast<std::size_t>(state.problems_list.selected)]];
    const std::string selected_id = std::to_string(selected.contest_id) + selected.index;
    const bool solved = catalog.solved_keys.contains(selected.key());
    const auto attempt_it = catalog.attempt_counts.find(selected.key());
    const int attempts = attempt_it != catalog.attempt_counts.end() ? attempt_it->second : 0;
    const std::string status_text = solved
        ? "solved"
        : (attempts > 0 ? std::to_string(attempts) + " attempt(s)" : "unsolved");

    rows.push_back(text(" "));
    rows.push_back(text(selected.name) | bold);
    rows.push_back(hbox({
        text(selected_id) | dim,
        text("  \xC2\xB7  rating " + (selected.rating ? std::to_string(*selected.rating) : "-")) | dim,
        text("  \xC2\xB7  " + status_text) | dim,
    }));
    if (!selected.tags.empty()) {
        if (hide_tags) {
            rows.push_back(text("tags hidden") | dim);
        } else {
            std::string tags;
            for (std::size_t i = 0; i < selected.tags.size(); ++i) {
                if (i > 0) {
                    tags += ", ";
                }
                tags += selected.tags[i];
            }
            rows.push_back(text(tags) | dim);
        }
    }

    return vbox(std::move(rows)) | flex;
}

Element render_submissions_screen(
    UiState& state,
    const Snapshot& snapshot,
    bool hide_tags,
    bool use_color
) {
    const int term_width = Terminal::Size().dimx;

    if (!snapshot.catalog_loaded) {
        Elements rows;
        if (!snapshot.catalog_error.empty()) {
            rows.push_back(styled_text("! " + snapshot.catalog_error, Color::Yellow, use_color));
            rows.push_back(text("Press r to retry.") | dim);
        } else if (snapshot.catalog_loading) {
            rows.push_back(text("Loading submissions...") | dim);
        } else {
            rows.push_back(text("Submissions are not loaded yet.") | dim);
            rows.push_back(text("Switch away and back or press r to load.") | dim);
        }
        return vbox(std::move(rows)) | flex;
    }

    const auto& catalog = *snapshot.catalog;
    const auto matches = ui::filter_submissions(catalog.submissions, state.submission_filter);
    const int name_width = submission_name_width(term_width);
    const int visible_rows = submissions_visible_rows();

    Elements rows;
    rows.push_back(hbox({
        text("\xE2\x80\xA2 ") | dim,
        text(std::to_string(catalog.submissions.size()) + " submissions") | dim,
        text("  \xC2\xB7  filter: " + ui::submission_filter_name(state.submission_filter)) | dim,
        text("  \xC2\xB7  shown " + std::to_string(matches.size())) | dim,
    }));

    if (!catalog.topic_stats.empty()) {
        std::string topic_summary = "Weak topics: ";
        const std::size_t shown = std::min<std::size_t>(4, catalog.topic_stats.size());
        for (std::size_t i = 0; i < shown; ++i) {
            if (i > 0) {
                topic_summary += "  \xC2\xB7  ";
            }
            const auto& stat = catalog.topic_stats[i];
            topic_summary += stat.tag + " " + std::to_string(stat.solved) + "/" +
                std::to_string(stat.attempts);
        }
        rows.push_back(text(topic_summary) | dim);
    }
    rows.push_back(text(" "));

    if (matches.empty()) {
        rows.push_back(text("No submissions match the current filter.") | dim);
        return vbox(std::move(rows)) | flex;
    }

    ui::clamp_list(state.submissions_list, matches.size(), visible_rows);
    rows.push_back(text(
        "  " + ui::pad_right("Date", 10) + "  " +
        ui::pad_right("ID", 8) + "  " +
        ui::pad_right("Verdict", 16) + "  " +
        ui::pad_right("Name", static_cast<std::size_t>(name_width))
    ) | dim);

    const int count = static_cast<int>(matches.size());
    const int end_row = std::min(count, state.submissions_list.scroll + visible_rows);
    for (int row = state.submissions_list.scroll; row < end_row; ++row) {
        const auto& submission = catalog.submissions[matches[static_cast<std::size_t>(row)]];
        const bool selected = row == state.submissions_list.selected;
        const std::string marker = selected ? "\xE2\x80\xBA " : "  ";
        Element marker_element = selected ? accent_text(marker, use_color) : text(marker);

        std::string name = "Unknown problem";
        const std::string key =
            std::to_string(submission.contest_id) + "/" + submission.problem_index;
        const auto problem_it = catalog.problem_index.find(key);
        if (problem_it != catalog.problem_index.end()) {
            name = catalog.problems[problem_it->second].name;
        }
        const std::string problem_id =
            std::to_string(submission.contest_id) + submission.problem_index;

        Element name_element = text(ui::pad_right(
            ui::truncate_text(name, static_cast<std::size_t>(name_width)),
            static_cast<std::size_t>(name_width)
        ));
        if (selected) {
            name_element = name_element | bold;
        }
        Element verdict_element = styled_text(
            ui::pad_right(ui::truncate_text(submission.verdict, 16), 16),
            submission.solved() ? Color::Green : Color::Red,
            use_color
        );

        Element line = hbox({
            marker_element,
            text(ui::pad_right(format_contest_date(submission.creation_time_seconds), 10)),
            text("  "),
            text(ui::pad_right(problem_id, 8)),
            text("  "),
            verdict_element,
            text("  "),
            name_element,
        });
        if (selected) {
            line = line | bold;
        }
        rows.push_back(line);
    }

    const auto& selected_submission = catalog.submissions[matches[static_cast<std::size_t>(state.submissions_list.selected)]];
    const std::string selected_key =
        std::to_string(selected_submission.contest_id) + "/" + selected_submission.problem_index;
    const auto selected_problem_it = catalog.problem_index.find(selected_key);
    const Problem* selected_problem = selected_problem_it != catalog.problem_index.end()
        ? &catalog.problems[selected_problem_it->second]
        : nullptr;

    rows.push_back(text(" "));
    rows.push_back(text(selected_problem != nullptr ? selected_problem->name : "Unknown problem") | bold);
    std::string submission_meta =
        std::to_string(selected_submission.contest_id) + selected_submission.problem_index;
    if (selected_problem != nullptr && selected_problem->rating) {
        submission_meta += "  \xC2\xB7  rating " + std::to_string(*selected_problem->rating);
    }
    rows.push_back(hbox({
        text(submission_meta) | dim,
        text("  \xC2\xB7  " + format_contest_date(selected_submission.creation_time_seconds)) | dim,
        text("  \xC2\xB7  " + selected_submission.verdict) | dim,
    }));
    if (selected_problem != nullptr && !selected_problem->tags.empty()) {
        if (hide_tags) {
            rows.push_back(text("tags hidden") | dim);
        } else {
            std::string tags;
            for (std::size_t i = 0; i < selected_problem->tags.size(); ++i) {
                if (i > 0) {
                    tags += ", ";
                }
                tags += selected_problem->tags[i];
            }
            rows.push_back(text(tags) | dim);
        }
    }

    return vbox(std::move(rows)) | flex;
}

Element render_settings_screen(
    UiState& state,
    const Config& cfg,
    const std::string& handle,
    const std::string& config_path,
    bool use_color
) {
    const auto keys = preference_keys();
    const int visible_rows = static_cast<int>(keys.size());
    ui::clamp_list(state.settings_list, keys.size(), visible_rows);

    Elements rows;
    rows.push_back(hbox({
        text("\xE2\x80\xA2 ") | dim,
        text("Handle ") | dim,
        text(handle) | bold,
        text("   Rating ") | dim,
        text(cfg.rating ? std::to_string(*cfg.rating) : "unrated") | bold,
        text("   Timezone ") | dim,
        text(cfg.timezone),
    }));
    rows.push_back(hbox({
        text("  API ") | dim,
        text(cfg.api_url),
    }));
    rows.push_back(text(" "));
    rows.push_back(section_label("Preferences"));
    for (int row = 0; row < visible_rows; ++row) {
        const std::string& key = keys[static_cast<std::size_t>(row)];
        const bool selected = row == state.settings_list.selected;
        const std::string marker = selected ? "\xE2\x80\xBA " : "  ";
        Element marker_element = selected ? accent_text(marker, use_color) : text(marker);

        std::string value = preference_value_string(cfg.preferences, key);
        if (selected && state.settings_edit_active) {
            value = state.settings_edit_buffer + "_";
        }
        Element key_element = text(ui::pad_right(key, 26));
        Element value_element = text(value);
        if (selected) {
            key_element = key_element | bold;
        }
        if (selected && state.settings_edit_active) {
            value_element = accent_text(value, use_color) | bold;
        }
        rows.push_back(hbox({
            marker_element,
            key_element,
            value_element,
        }));
    }

    rows.push_back(text(" "));
    rows.push_back(section_label("Paths"));
    rows.push_back(overview_row("Config", text(config_path)));
    rows.push_back(overview_row("Database", text(cache_database_path().string())));
    rows.push_back(overview_row("Cache", text(resolve_cache_dir().string())));

    return vbox(std::move(rows)) | flex;
}

std::string format_tui_clock(std::int64_t timestamp) {
    if (timestamp <= 0) {
        return "--:--:--";
    }
    const auto sys_time = std::chrono::system_clock::time_point{std::chrono::seconds{timestamp}};
    const auto day_point = std::chrono::floor<std::chrono::days>(sys_time);
    const std::chrono::hh_mm_ss time{sys_time - day_point};
    std::ostringstream out;
    out << std::setfill('0') << std::setw(2) << time.hours().count() << ':'
        << std::setw(2) << time.minutes().count() << ':'
        << std::setw(2) << time.seconds().count();
    return out.str();
}

std::string format_tui_datetime(std::int64_t timestamp) {
    if (timestamp <= 0) {
        return "-";
    }
    const auto sys_time = std::chrono::system_clock::time_point{std::chrono::seconds{timestamp}};
    const auto day_point = std::chrono::floor<std::chrono::days>(sys_time);
    const std::chrono::year_month_day date{day_point};
    const std::chrono::hh_mm_ss time{sys_time - day_point};
    std::ostringstream out;
    out << std::setfill('0') << std::setw(4) << static_cast<int>(date.year()) << '-'
        << std::setw(2) << static_cast<unsigned>(date.month()) << '-'
        << std::setw(2) << static_cast<unsigned>(date.day()) << ' '
        << std::setw(2) << time.hours().count() << ':'
        << std::setw(2) << time.minutes().count();
    return out.str();
}

std::string format_tui_duration(std::int64_t seconds) {
    if (seconds < 0) {
        seconds = 0;
    }
    const std::int64_t hours = seconds / 3600;
    const std::int64_t minutes = (seconds % 3600) / 60;
    const std::int64_t secs = seconds % 60;
    std::ostringstream out;
    if (hours > 0) {
        out << hours << "h" << minutes << "m";
    } else if (minutes > 0) {
        out << minutes << "m" << secs << "s";
    } else {
        out << secs << "s";
    }
    return out.str();
}

std::string tui_segment_label(const SessionSegment& segment) {
    if (segment.contest_id && !segment.problem_index.empty()) {
        return std::to_string(*segment.contest_id) + segment.problem_index;
    }
    if (!segment.label.empty()) {
        return segment.label;
    }
    return "freeform";
}

int session_history_visible_rows() {
    const auto term = Terminal::Size();
    return std::clamp(term.dimy - 16, 3, 14);
}

int session_snapshot_visible_rows() {
    const auto term = Terminal::Size();
    return std::clamp(term.dimy - 25, 2, 6);
}

int session_viewer_visible_lines() {
    const auto term = Terminal::Size();
    return std::max(3, term.dimy - 9);
}

const SessionDetails* review_session_details(const UiState& state, const std::string& id) {
    if (id.empty()) {
        return nullptr;
    }
    for (const auto& details : state.session.history) {
        if (details.session.id == id) {
            return &details;
        }
    }
    return nullptr;
}

const SessionDetails* current_session_details(const UiState& state) {
    if (!state.session.review_id.empty()) {
        if (const auto* details = review_session_details(state, state.session.review_id)) {
            return details;
        }
    }
    if (state.session.active) {
        return &*state.session.active;
    }
    return nullptr;
}

std::vector<std::string> split_text_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        const auto pos = text.find('\n', start);
        if (pos == std::string::npos) {
            lines.push_back(text.substr(start));
            break;
        }
        lines.push_back(text.substr(start, pos - start));
        start = pos + 1;
    }
    return lines;
}

void open_snapshot_viewer(
    UiState& state,
    const SessionDetails& details,
    int index,
    bool diff_mode
) {
    auto& session_state = state.session;
    session_state.snapshot_view_open = true;
    session_state.snapshot_diff = diff_mode;
    session_state.snapshot_scroll = 0;
    session_state.snapshot_lines.clear();
    session_state.snapshot_title = "Snapshot";
    session_state.snapshot_index = index;
    if (details.snapshots.empty()) {
        session_state.snapshot_lines.push_back("No snapshots available for this session.");
        return;
    }
    index = std::clamp(index, 0, static_cast<int>(details.snapshots.size()) - 1);
    session_state.snapshot_index = index;
    session_state.snapshot_list.selected = index;
    const auto& meta = details.snapshots[static_cast<std::size_t>(index)];
    const auto target = session_snapshot(meta.id, true);
    if (!target) {
        session_state.snapshot_title = "Snapshot #" + std::to_string(meta.id);
        session_state.snapshot_lines.push_back("Snapshot metadata could not be loaded.");
        return;
    }
    if (diff_mode) {
        const int prev_index = ui::previous_snapshot_for_file(details.snapshots, index);
        if (prev_index < 0) {
            session_state.snapshot_title = "Diff snapshot #" + std::to_string(target->id);
            session_state.snapshot_lines.push_back("No previous snapshot for this file to diff against.");
            return;
        }
        const auto& base_meta = details.snapshots[static_cast<std::size_t>(prev_index)];
        const auto base = session_snapshot(base_meta.id, true);
        if (!base) {
            session_state.snapshot_title = "Diff snapshot #" + std::to_string(target->id);
            session_state.snapshot_lines.push_back("Previous snapshot metadata could not be loaded.");
            return;
        }
        session_state.snapshot_title = "Diff #" + std::to_string(base->id) + " -> #" +
            std::to_string(target->id) + "  \xC2\xB7  " + format_tui_clock(target->ts) +
            "  \xC2\xB7  " + snapshot_trigger_to_string(target->trigger);
        if (!base->content || !target->content) {
            session_state.snapshot_lines.push_back(
                "Snapshot content unavailable (pruned by retention mode or exceeded size limit)."
            );
            return;
        }
        const DiffStats stats = compute_diff_stats(*base->content, *target->content);
        session_state.snapshot_lines.push_back(
            "--- snapshot " + std::to_string(base->id) + " (" + format_tui_clock(base->ts) + ")"
        );
        session_state.snapshot_lines.push_back(
            "+++ snapshot " + std::to_string(target->id) + " (" +
            format_tui_clock(target->ts) + ")"
        );
        if (stats.patch.empty()) {
            session_state.snapshot_lines.push_back("(no changes)");
        } else {
            auto patch_lines = split_text_lines(stats.patch);
            session_state.snapshot_lines.insert(
                session_state.snapshot_lines.end(),
                patch_lines.begin(),
                patch_lines.end()
            );
        }
        return;
    }

    session_state.snapshot_title = "Snapshot #" + std::to_string(target->id) + "  \xC2\xB7  " +
        format_tui_clock(target->ts) + "  \xC2\xB7  " +
        snapshot_trigger_to_string(target->trigger);
    if (!target->label.empty()) {
        session_state.snapshot_title += "  \xC2\xB7  " + target->label;
    }
    if (!target->content) {
        session_state.snapshot_lines.push_back(
            "Snapshot content unavailable (pruned by retention mode or exceeded size limit)."
        );
        return;
    }
    auto lines = split_text_lines(*target->content);
    if (lines.empty()) {
        lines.push_back("(empty file)");
    }
    for (std::size_t i = 0; i < lines.size(); ++i) {
        std::ostringstream out;
        out << std::setfill(' ') << std::setw(5) << (i + 1) << " | " << lines[i];
        session_state.snapshot_lines.push_back(out.str());
    }
}

void refresh_session_tui_state(
    const Config& cfg,
    const std::string& handle,
    UiState& state,
    bool force_history
) {
    try {
        auto active = describe_active_session(cfg, handle);
        bool active_changed = active.has_value() != state.session.active.has_value();
        if (active && state.session.active) {
            active_changed = active->session.id != state.session.active->session.id;
        }
        state.session.active = std::move(active);
        if (force_history || active_changed || !state.session.history_loaded) {
            std::vector<SessionDetails> history;
            for (const auto& session : list_sessions(cfg, handle, 20)) {
                if (auto details = describe_session(cfg, session.id)) {
                    history.push_back(std::move(*details));
                }
            }
            state.session.history = std::move(history);
            state.session.history_loaded = true;
        }
        state.session.error.clear();
        if (!state.session.review_id.empty() &&
            review_session_details(state, state.session.review_id) == nullptr) {
            state.session.review_id.clear();
        }
    } catch (const std::exception& err) {
        state.session.error = err.what();
    }
}

const std::vector<RetentionMode>& stop_retention_choices() {
    static const std::vector<RetentionMode> kChoices = {
        RetentionMode::All,
        RetentionMode::Submissions,
        RetentionMode::Activity,
        RetentionMode::Delete,
    };
    return kChoices;
}

const std::vector<RetentionMode>& save_retention_choices() {
    static const std::vector<RetentionMode> kChoices = {
        RetentionMode::All,
        RetentionMode::Submissions,
        RetentionMode::Activity,
    };
    return kChoices;
}

std::vector<std::string> session_modal_labels(SessionModal modal) {
    switch (modal) {
    case SessionModal::StopRetention:
        return {
            "All \xE2\x80\x94 keep activity and all snapshots",
            "Submissions \xE2\x80\x94 keep snapshots near submissions",
            "Activity \xE2\x80\x94 keep timeline, drop snapshot content",
            "Delete \xE2\x80\x94 remove this session completely",
            "Cancel",
        };
    case SessionModal::SaveRetention:
        return {
            "All \xE2\x80\x94 keep available snapshot content",
            "Submissions \xE2\x80\x94 keep only snapshots near submissions",
            "Activity \xE2\x80\x94 drop all snapshot content",
            "Cancel",
        };
    case SessionModal::DeleteConfirm:
        return {"Cancel", "Delete session permanently"};
    case SessionModal::SegmentReview:
    case SessionModal::None:
        break;
    }
    return {};
}

Element render_session_start_prompt(const UiState& state, bool use_color) {
    Elements rows;
    rows.push_back(accent_text("Start session", use_color) | bold);
    rows.push_back(text(" "));
    if (state.session.start_problem) {
        const auto& problem = *state.session.start_problem;
        rows.push_back(hbox({
            text("Problem  ") | dim,
            text(std::to_string(problem.contest_id) + problem.index) | bold,
            text("  " + problem.name),
        }));
    }
    rows.push_back(text(" "));
    rows.push_back(hbox({
        text("File path  ") | dim,
        text(state.session.start_path + "_") | bold,
    }));
    rows.push_back(text(" "));
    rows.push_back(text("Enter starts a background watcher; the session continues even if you exit the TUI.") | dim);
    rows.push_back(text("Esc cancels.") | dim);
    return vbox(std::move(rows)) | flex;
}

Element render_session_modal(const UiState& state, bool use_color) {
    Elements rows;
    std::string title;
    switch (state.session.modal) {
    case SessionModal::StopRetention:
        title = "Stop session " + state.session.modal_target_id + " \xE2\x80\x94 choose retention";
        break;
    case SessionModal::SaveRetention:
        title = "Save session " + state.session.modal_target_id + " \xE2\x80\x94 retention mode";
        break;
    case SessionModal::DeleteConfirm:
        title = "Delete session " + state.session.modal_target_id + "?";
        break;
    case SessionModal::SegmentReview:
        return text("");
    case SessionModal::None:
        return text("");
    }
    rows.push_back(accent_text(title, use_color) | bold);
    rows.push_back(text(" "));
    const auto labels = session_modal_labels(state.session.modal);
    for (std::size_t i = 0; i < labels.size(); ++i) {
        const bool selected = static_cast<int>(i) == state.session.modal_index;
        const std::string marker = selected ? "\xE2\x80\xBA " : "  ";
        Element line = hbox({
            selected ? accent_text(marker, use_color) : text(marker),
            text(labels[i]),
        });
        if (selected) {
            line = line | bold;
        }
        rows.push_back(line);
    }
    rows.push_back(text(" "));
    if (state.session.modal == SessionModal::DeleteConfirm) {
        rows.push_back(text("This removes tracked events, snapshots and submission links.") | dim);
    }
    rows.push_back(text("\xE2\x86\x91\xE2\x86\x93 choose  \xC2\xB7  Enter confirm  \xC2\xB7  Esc cancel") | dim);
    return vbox(std::move(rows)) | flex;
}

Element render_snapshot_viewer(UiState& state, bool use_color) {
    const auto term = Terminal::Size();
    const int visible = session_viewer_visible_lines();
    auto& session_state = state.session;
    const int line_count = static_cast<int>(session_state.snapshot_lines.size());
    const int max_scroll = std::max(0, line_count - visible);
    session_state.snapshot_scroll = std::clamp(session_state.snapshot_scroll, 0, max_scroll);

    Elements rows;
    rows.push_back(accent_text(session_state.snapshot_title, use_color) | bold);
    rows.push_back(text(
        session_state.snapshot_diff
            ? "mode: diff (d content \xC2\xB7 [ ] prev/next snapshot)"
            : "mode: content (d diff \xC2\xB7 [ ] prev/next snapshot)"
    ) | dim);
    rows.push_back(separatorLight() | dim);

    const int end = std::min(line_count, session_state.snapshot_scroll + visible);
    for (int i = session_state.snapshot_scroll; i < end; ++i) {
        const std::string& line = session_state.snapshot_lines[static_cast<std::size_t>(i)];
        Element element = text(ui::truncate_text(
            line,
            static_cast<std::size_t>(std::max(20, term.dimx - 4))
        ));
        if (use_color && session_state.snapshot_diff && !line.empty()) {
            if (line.size() >= 3 && line[0] == '-' && line[1] == '-' && line[2] == '-') {
                element = element | dim;
            } else if (line.front() == '+') {
                element = element | ftxui::color(Color::Green);
            } else if (line.front() == '-') {
                element = element | ftxui::color(Color::Red);
            }
        }
        rows.push_back(element);
    }
    if (line_count == 0) {
        rows.push_back(text("(empty)") | dim);
    }
    rows.push_back(filler());
    rows.push_back(text(
        "\xE2\x86\x91\xE2\x86\x93 scroll  \xC2\xB7  PgUp/PgDn page  \xC2\xB7  [ ] snapshot  \xC2\xB7  d diff/content  \xC2\xB7  Esc close"
    ) | dim);
    return vbox(std::move(rows)) | flex;
}

Element session_history_row(
    const SessionDetails& details,
    bool selected,
    bool use_color
) {
    const auto& session = details.session;
    const std::string marker = selected ? "\xE2\x80\xBA " : "  ";
    Element marker_element = selected ? accent_text(marker, use_color) : text(marker);

    std::string problem = "-";
    if (!details.segments.empty()) {
        problem = tui_segment_label(details.segments.front());
        if (details.segments.size() > 1) {
            problem += "+" + std::to_string(details.segments.size() - 1);
        }
    }
    Element line = hbox({
        marker_element,
        text(ui::pad_right(ui::truncate_text(session.id, 22), 22)),
        text(" "),
        text(ui::pad_right(format_tui_datetime(session.started_at), 16)),
        text(" "),
        text(ui::pad_right(format_tui_duration(details.summary.duration_seconds), 7)),
        text(" "),
        text(ui::pad_right(ui::truncate_text(problem, 11), 11)),
        text(" "),
        text(ui::pad_right(ui::truncate_text(session_status_to_string(session.status), 9), 9)),
        text(" "),
        text(ui::pad_left(std::to_string(details.summary.edit_count), 4)),
        text(" "),
        text(ui::pad_left(std::to_string(details.summary.snapshot_count), 4)),
    });
    if (selected) {
        line = line | bold;
    }
    return line;
}

Element render_segment_review_modal(
    const UiState& state,
    const SessionDetails* details,
    bool use_color
) {
    Elements rows;
    rows.push_back(accent_text("Review segments", use_color) | bold);
    if (details == nullptr || details->segments.empty()) {
        rows.push_back(text(" "));
        rows.push_back(text("No segments to review.") | dim);
        rows.push_back(text("Esc close") | dim);
        return vbox(std::move(rows)) | flex;
    }
    rows.push_back(text("Session " + details->session.id + "  \xC2\xB7  " +
                        std::to_string(details->segments.size()) + " segment(s)") | dim);
    rows.push_back(text(" "));
    const int count = static_cast<int>(details->segments.size());
    const int selected_index = std::clamp(state.session.modal_index, 0, count - 1);
    for (int i = 0; i < count; ++i) {
        const auto& segment = details->segments[static_cast<std::size_t>(i)];
        const bool selected = i == selected_index;
        const std::string marker = selected ? "\xE2\x80\xBA " : "  ";
        std::string extra = segment.label;
        if (!segment.problem_name.empty()) {
            if (!extra.empty()) {
                extra += " / ";
            }
            extra += segment.problem_name;
        }
        Element line = hbox({
            selected ? accent_text(marker, use_color) : text(marker),
            text("#" + ui::pad_left(std::to_string(segment.id), 2) + " "),
            text(ui::pad_right(ui::truncate_text(tui_segment_label(segment), 10), 10)) | bold,
            text(" "),
            text(ui::pad_right(ui::truncate_text(segment.status, 8), 8)),
            text(" "),
            text(ui::pad_right(segment.source + "/" + segment.confidence, 16)),
            text(" "),
            styled_text(
                segment.confirmed ? "confirmed" : "proposed ",
                segment.confirmed ? Color::Green : Color::Yellow,
                use_color
            ),
            text("  "),
            text(ui::truncate_text(extra, 24)) | dim,
        });
        if (selected) {
            line = line | bold;
        }
        rows.push_back(line);
    }
    rows.push_back(text(" "));
    rows.push_back(text(
        "c confirm segment  \xC2\xB7  u unassign  \xC2\xB7  w switch shared file (active session)  \xC2\xB7  Esc close"
    ) | dim);
    return vbox(std::move(rows)) | flex;
}

Element render_session_screen(
    UiState& state,
    const Config& cfg,
    const std::string& handle,
    const std::string& config_path,
    bool use_color
) {
    (void)handle;
    (void)config_path;
    const SessionDetails* details = current_session_details(state);
    if (state.session.modal == SessionModal::SegmentReview) {
        return render_segment_review_modal(state, details, use_color);
    }
    if (state.session.modal != SessionModal::None) {
        return render_session_modal(state, use_color);
    }
    if (state.session.snapshot_view_open) {
        return render_snapshot_viewer(state, use_color);
    }

    const auto term = Terminal::Size();
    if (details == nullptr) {
        Elements rows;
        rows.push_back(hbox({
            text("\xE2\x80\xA2 ") | dim,
            text("Session history") | bold,
            text("  \xC2\xB7  ") | dim,
            text(std::to_string(state.session.history.size()) + " session(s)") | dim,
        }));
        rows.push_back(text("No active session. Start one from Problems or Recommendations with `g`.") | dim);
        if (!state.session.error.empty()) {
            rows.push_back(styled_text("! " + state.session.error, Color::Yellow, use_color));
        }
        rows.push_back(text(" "));
        if (state.session.history.empty()) {
            rows.push_back(text("No sessions recorded yet.") | dim);
            return vbox(std::move(rows)) | flex;
        }

        const int visible = session_history_visible_rows();
        ui::clamp_list(state.session.history_list, state.session.history.size(), visible);
        rows.push_back(text(
            "  " + ui::pad_right("ID", 22) + " " +
            ui::pad_right("Started", 16) + " " +
            ui::pad_right("Dur", 7) + " " +
            ui::pad_right("Problem", 11) + " " +
            ui::pad_right("Status", 9) + " " +
            ui::pad_left("Edit", 4) + " " +
            ui::pad_left("Snap", 4)
        ) | dim);

        const int count = static_cast<int>(state.session.history.size());
        const int end_row = std::min(count, state.session.history_list.scroll + visible);
        for (int row = state.session.history_list.scroll; row < end_row; ++row) {
            rows.push_back(session_history_row(
                state.session.history[static_cast<std::size_t>(row)],
                row == state.session.history_list.selected,
                use_color
            ));
        }
        return vbox(std::move(rows)) | flex;
    }

    const bool is_review = !state.session.review_id.empty() &&
        review_session_details(state, state.session.review_id) == details;
    Elements rows;
    rows.push_back(hbox({
        text("\xE2\x80\xA2 ") | dim,
        text("Session " + details->session.id) | bold,
        text("  ") | dim,
        styled_text(
            session_status_to_string(details->session.status),
            details->session.status == SessionStatus::Active ? Color::Green : Color::GrayLight,
            use_color
        ),
        text("  \xC2\xB7  " + session_mode_to_string(details->session.mode)) | dim,
        !is_review && details->session.status == SessionStatus::Active
            ? styled_text("  \xC2\xB7  LIVE", Color::Green, use_color)
            : styled_text("  \xC2\xB7  review", Color::Yellow, use_color),
    }));

    std::string problem_line = "Problems: ";
    if (details->segments.empty()) {
        problem_line += "-";
    } else {
        for (std::size_t i = 0; i < details->segments.size(); ++i) {
            if (i > 0) {
                problem_line += ", ";
            }
            problem_line += tui_segment_label(details->segments[i]);
            if (!details->segments[i].problem_name.empty()) {
                problem_line += " (" + details->segments[i].problem_name + ")";
            }
        }
    }
    rows.push_back(text(problem_line) | dim);
    if (!details->files.empty()) {
        std::string file_line = "Files: ";
        if (details->files.size() == 1) {
            file_line += details->files.front().path;
        } else {
            file_line += details->files.front().path + " (+" +
                std::to_string(details->files.size() - 1) + " more)";
        }
        rows.push_back(text(ui::truncate_text(file_line, static_cast<std::size_t>(std::max(20, term.dimx - 4)))) | dim);
    }
    rows.push_back(hbox({
        text("Duration ") | dim,
        text(format_tui_duration(details->summary.duration_seconds)) | bold,
        text("  \xC2\xB7  Active ") | dim,
        text(format_tui_duration(details->summary.active_seconds)),
        text("  \xC2\xB7  Edits ") | dim,
        text(std::to_string(details->summary.edit_count)),
        text("  \xC2\xB7  Snapshots ") | dim,
        text(std::to_string(details->summary.snapshot_count)),
        text("  \xC2\xB7  Retention ") | dim,
        text(retention_mode_to_string(details->session.retention)),
    }));
    if (details->submission_stats.submission_count > 0) {
        rows.push_back(hbox({
            text("Submissions ") | dim,
            text(std::to_string(details->submission_stats.submission_count)) | bold,
            text("  \xC2\xB7  ") | dim,
            styled_text(
                details->submission_stats.solved ? "solved" : "unsolved",
                details->submission_stats.solved ? Color::Green : Color::Yellow,
                use_color
            ),
            details->submission_stats.first_ok_offset_seconds
                ? text("  \xC2\xB7  first AC +" + format_tui_duration(*details->submission_stats.first_ok_offset_seconds)) | dim
                : text(""),
        }));
    } else if (!is_review) {
        rows.push_back(text("No submissions linked yet \xC2\xB7 press r to refresh/sync") | dim);
    }

    rows.push_back(text(" "));
    rows.push_back(text(
        "Activity  (edits per " + std::to_string(details->timeline.bucket_seconds) + "s)"
    ) | dim);
    SessionChartOptions chart_options;
    chart_options.width = std::max(30, term.dimx - 4);
    chart_options.height = std::clamp(term.dimy - 28, 2, 5);
    chart_options.ascii = false;
    chart_options.color = false;
    for (const auto& line : render_session_timeline(details->timeline, chart_options)) {
        rows.push_back(text(line) | dim);
    }

    if (details->segments.size() > 1) {
        rows.push_back(text(" "));
        rows.push_back(text("Segments") | dim);
        const std::size_t shown_segments = std::min<std::size_t>(details->segments.size(), 4);
        for (std::size_t i = 0; i < shown_segments; ++i) {
            const auto& segment = details->segments[i];
            const auto summary = compute_segment_summary(
                segment,
                details->events,
                details->files,
                0,
                cfg.session.idle_threshold_seconds
            );
            rows.push_back(hbox({
                text("  #" + ui::pad_left(std::to_string(segment.id), 2) + "  ") | dim,
                text(ui::pad_right(ui::truncate_text(tui_segment_label(segment), 10), 10)) | bold,
                text(" "),
                text(ui::pad_right(ui::truncate_text(segment.status, 8), 8)),
                text(" edits " + std::to_string(summary.edit_count)) | dim,
                text("  active " + format_tui_duration(summary.active_seconds)) | dim,
                text("  " + segment.source) | dim,
            }));
        }
        if (details->segments.size() > shown_segments) {
            rows.push_back(text("  ... " + std::to_string(details->segments.size() - shown_segments) +
                                 " more segment(s)") | dim);
        }
    }

    rows.push_back(text(" "));
    rows.push_back(hbox({
        text("Snapshots") | dim,
        text("  \xE2\x86\x91\xE2\x86\x93 select  \xC2\xB7  v view  \xC2\xB7  d diff") | dim,
    }));
    if (details->snapshots.empty()) {
        rows.push_back(text("  No snapshots.") | dim);
    } else {
        const int visible = session_snapshot_visible_rows();
        ui::clamp_list(state.session.snapshot_list, details->snapshots.size(), visible);
        const int count = static_cast<int>(details->snapshots.size());
        const int end_row = std::min(count, state.session.snapshot_list.scroll + visible);
        for (int row = state.session.snapshot_list.scroll; row < end_row; ++row) {
            const auto& snapshot = details->snapshots[static_cast<std::size_t>(row)];
            const bool selected = row == state.session.snapshot_list.selected;
            const std::string marker = selected ? "\xE2\x80\xBA " : "  ";
            Element line = hbox({
                selected ? accent_text(marker, use_color) : text(marker),
                text(ui::pad_left(std::to_string(snapshot.id), 4)),
                text(" "),
                text(format_tui_clock(snapshot.ts)),
                text(" "),
                text(ui::pad_right(snapshot_trigger_to_string(snapshot.trigger), 10)),
                text(" "),
                text(ui::pad_right(ui::truncate_text(snapshot.label, 12), 12)),
                text(" "),
                text(ui::pad_left(std::to_string(snapshot.lines), 5) + " lines"),
                text("  "),
                text(ui::pad_left(std::to_string(snapshot.size_bytes), 7) + " B"),
                text("  "),
                styled_text(
                    (snapshot.has_content || snapshot.content.has_value()) ? "stored" : "pruned",
                    (snapshot.has_content || snapshot.content.has_value()) ? Color::GrayLight : Color::Yellow,
                    use_color
                ),
            });
            if (selected) {
                line = line | bold;
            }
            rows.push_back(line);
        }
    }

    if (!details->submissions.empty()) {
        rows.push_back(text(" "));
        rows.push_back(text("Recent submissions") | dim);
        const std::size_t shown = std::min<std::size_t>(details->submissions.size(), 2);
        for (std::size_t i = details->submissions.size() - shown; i < details->submissions.size(); ++i) {
            const auto& submission = details->submissions[i];
            rows.push_back(hbox({
                text("  " + format_tui_clock(submission.creation_time_seconds)) | dim,
                text("  "),
                styled_text(
                    ui::pad_right(submission.verdict, 14),
                    submission.solved() ? Color::Green : Color::Red,
                    use_color
                ),
                text("  +" + format_tui_duration(
                    std::max<std::int64_t>(0, submission.creation_time_seconds - details->session.started_at)
                )) | dim,
            }));
        }
    }

    return vbox(std::move(rows)) | flex;
}

std::string session_footer_hint(const UiState& state) {
    if (state.session.start_prompt) {
        return "type file path  \xC2\xB7  Enter start session  \xC2\xB7  Esc cancel";
    }
    if (state.session.modal == SessionModal::SegmentReview) {
        return "\xE2\x86\x91\xE2\x86\x93 select  \xC2\xB7  c confirm  \xC2\xB7  u unassign  \xC2\xB7  w switch  \xC2\xB7  Esc close";
    }
    if (state.session.modal != SessionModal::None) {
        return "\xE2\x86\x91\xE2\x86\x93 choose  \xC2\xB7  Enter confirm  \xC2\xB7  Esc cancel";
    }
    if (state.session.snapshot_view_open) {
        return "\xE2\x86\x91\xE2\x86\x93 scroll  \xC2\xB7  [ ] snapshot  \xC2\xB7  d diff/content  \xC2\xB7  Esc close";
    }
    const SessionDetails* details = current_session_details(state);
    if (details != nullptr) {
        if (!state.session.review_id.empty()) {
            return "\xE2\x86\x91\xE2\x86\x93 snapshots  \xC2\xB7  v view  \xC2\xB7  d diff  \xC2\xB7  e segments  \xC2\xB7  m save  \xC2\xB7  D delete  \xC2\xB7  Esc back";
        }
        return "\xE2\x86\x91\xE2\x86\x93 snapshots  \xC2\xB7  v view  \xC2\xB7  d diff  \xC2\xB7  e segments  \xC2\xB7  w switch  \xC2\xB7  x stop  \xC2\xB7  r refresh";
    }
    return "\xE2\x86\x91\xE2\x86\x93 select  \xC2\xB7  Enter review  \xC2\xB7  e segments  \xC2\xB7  m save  \xC2\xB7  D delete  \xC2\xB7  Tab switch";
}

Element render_help_screen(bool use_color) {
    Elements rows;
    Element title = text("Key bindings") | bold;
    if (use_color) {
        title = title | ftxui::color(Color::CyanLight);
    }
    rows.push_back(title);
    rows.push_back(text(" "));
    rows.push_back(text("Global") | dim);
    rows.push_back(text("  Tab / Shift+Tab / \xE2\x86\x90\xE2\x86\x92   switch tab"));
    rows.push_back(text("  1..7                          jump to tab"));
    rows.push_back(text("  r                             refresh rating, data and recommendations"));
    rows.push_back(text("  t                             show/hide problem tags"));
    rows.push_back(text("  ?                             help"));
    rows.push_back(text("  q / Esc                       quit"));
    rows.push_back(text(" "));
    rows.push_back(text("Rating") | dim);
    rows.push_back(text("  \xE2\x86\x91\xE2\x86\x93 / j/k                       select contest"));
    rows.push_back(text("Recommendations") | dim);
    rows.push_back(text("  \xE2\x86\x91\xE2\x86\x93                             select"));
    rows.push_back(text("  o / s                         open problem / submit page"));
    rows.push_back(text("  k / e / h / i                 skip / too easy / too hard / interested"));
    rows.push_back(text("  g                             start session for selected problem"));
    rows.push_back(text("Problems") | dim);
    rows.push_back(text("  /                             search name, ID or tag"));
    rows.push_back(text("  f                             cycle filter"));
    rows.push_back(text("  o / s                         open / submit"));
    rows.push_back(text("  g                             start session for selected problem"));
    rows.push_back(text("Submissions") | dim);
    rows.push_back(text("  f                             cycle filter"));
    rows.push_back(text("Session") | dim);
    rows.push_back(text("  \xE2\x86\x91\xE2\x86\x93 / j/k                       select history row or snapshot"));
    rows.push_back(text("  Enter / v                     review selected session or view snapshot"));
    rows.push_back(text("  d                             diff selected snapshot vs previous"));
    rows.push_back(text("  x                             stop active session (retention modal)"));
    rows.push_back(text("  e                             review/confirm/merge/unassign segments"));
    rows.push_back(text("  w                             switch shared file to next segment (active)"));
    rows.push_back(text("  m / D                         save retention mode / delete session"));
    rows.push_back(text("  Esc                           close viewer or leave review"));
    rows.push_back(text("Settings") | dim);
    rows.push_back(text("  \xE2\x86\x91\xE2\x86\x93                             select preference"));
    rows.push_back(text("  e / Enter                     edit selected preference"));
    rows.push_back(text("  Esc                           cancel edit"));
    return vbox(std::move(rows)) | flex;
}

Element render_tui(
    UiState& state,
    const Snapshot& snapshot,
    const Config& cfg,
    const std::string& handle,
    const std::string& config_path,
    bool use_color
) {
    const std::string rating_value = current_rating_text(snapshot, cfg.rating);
    const std::string sync_status =
        (snapshot.loading || snapshot.recommendation_loading || snapshot.catalog_loading)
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

    const int term_width = Terminal::Size().dimx;
    const bool compact_tabs = term_width < 84;
    const std::vector<std::pair<std::string, int>> tabs_spec = compact_tabs
        ? std::vector<std::pair<std::string, int>>{
              {"Dash", ui::kTuiTabDashboard},
              {"Rating", ui::kTuiTabRating},
              {"Recs", ui::kTuiTabRecommendations},
              {"Problems", ui::kTuiTabProblems},
              {"Subs", ui::kTuiTabSubmissions},
              {"Session", ui::kTuiTabSession},
              {"Settings", ui::kTuiTabSettings},
          }
        : std::vector<std::pair<std::string, int>>{
              {"Dashboard", ui::kTuiTabDashboard},
              {"Rating", ui::kTuiTabRating},
              {"Recommendations", ui::kTuiTabRecommendations},
              {"Problems", ui::kTuiTabProblems},
              {"Submissions", ui::kTuiTabSubmissions},
              {"Session", ui::kTuiTabSession},
              {"Settings", ui::kTuiTabSettings},
          };
    Elements tab_elements;
    for (std::size_t i = 0; i < tabs_spec.size(); ++i) {
        if (i > 0) {
            tab_elements.push_back(text(compact_tabs ? "  " : "   "));
        }
        tab_elements.push_back(tab_element(tabs_spec[i].first, tabs_spec[i].second));
    }
    const Element tabs = hbox(std::move(tab_elements));

    std::string footer_hint;
    if (state.show_help) {
        footer_hint = "? or Esc close  \xC2\xB7  q quit";
    } else if (state.session.start_prompt || state.session.modal != SessionModal::None ||
               state.session.snapshot_view_open || state.tab == ui::kTuiTabSession) {
        footer_hint = session_footer_hint(state);
    } else if (state.tab == ui::kTuiTabRating) {
        footer_hint =
            "\xE2\x86\x91\xE2\x86\x93 select  \xC2\xB7  Tab switch  \xC2\xB7  r refresh  \xC2\xB7  q quit";
    } else if (state.tab == ui::kTuiTabRecommendations) {
        footer_hint =
            "\xE2\x86\x91\xE2\x86\x93 select  \xC2\xB7  o open  \xC2\xB7  s submit  \xC2\xB7  "
            "k/e/h/i  \xC2\xB7  t tags  \xC2\xB7  Tab  \xC2\xB7  r refresh  \xC2\xB7  q quit";
    } else if (state.tab == ui::kTuiTabProblems) {
        footer_hint = state.problem_search_active
            ? "type to search  \xC2\xB7  Enter apply  \xC2\xB7  Esc cancel"
            : "\xE2\x86\x91\xE2\x86\x93 select  \xC2\xB7  / search  \xC2\xB7  f filter  \xC2\xB7  "
              "o open  \xC2\xB7  s submit  \xC2\xB7  t tags  \xC2\xB7  Tab  \xC2\xB7  r refresh  \xC2\xB7  q quit";
    } else if (state.tab == ui::kTuiTabSubmissions) {
        footer_hint =
            "\xE2\x86\x91\xE2\x86\x93 select  \xC2\xB7  f filter  \xC2\xB7  o open  \xC2\xB7  "
            "s submit  \xC2\xB7  t tags  \xC2\xB7  Tab  \xC2\xB7  r refresh  \xC2\xB7  q quit";
    } else if (state.tab == ui::kTuiTabSettings) {
        footer_hint = state.settings_edit_active
            ? "type value  \xC2\xB7  Enter save  \xC2\xB7  Esc cancel"
            : "\xE2\x86\x91\xE2\x86\x93 select  \xC2\xB7  e edit  \xC2\xB7  Tab switch  \xC2\xB7  "
              "r refresh  \xC2\xB7  q quit";
    } else {
        footer_hint = "Tab switch  \xC2\xB7  r refresh  \xC2\xB7  q quit";
    }
    const Element footer = text(state.status.empty() ? footer_hint : state.status) | dim;

    Element content;
    if (state.show_help) {
        content = render_help_screen(use_color);
    } else if (state.session.start_prompt) {
        content = render_session_start_prompt(state, use_color);
    } else if (state.tab == ui::kTuiTabSession) {
        content = render_session_screen(state, cfg, handle, config_path, use_color);
    } else if (state.tab == ui::kTuiTabDashboard) {
        content = render_dashboard(snapshot, cfg, handle, use_color);
    } else if (state.tab == ui::kTuiTabRating) {
        content = render_rating_screen(state, snapshot, use_color);
    } else if (state.tab == ui::kTuiTabRecommendations) {
        content = render_recommendations_screen(state, snapshot, cfg, use_color);
    } else if (state.tab == ui::kTuiTabProblems) {
        content = render_problems_screen(state, snapshot, cfg.preferences.hide_tags, use_color);
    } else if (state.tab == ui::kTuiTabSubmissions) {
        content = render_submissions_screen(state, snapshot, cfg.preferences.hide_tags, use_color);
    } else {
        content = render_settings_screen(state, cfg, handle, config_path, use_color);
    }

    return vbox({
        header,
        tabs,
        separatorLight() | dim,
        content | flex,
        footer,
    }) | borderEmpty;
}

std::shared_ptr<const CatalogData> load_catalog_data(const std::string& handle) {
    auto data = std::make_shared<CatalogData>();
    CacheDatabase database;
    data->problems = database.load_problems();
    data->submissions = database.load_submissions(handle);

    data->problem_index.reserve(data->problems.size());
    for (std::size_t i = 0; i < data->problems.size(); ++i) {
        data->problem_index.emplace(data->problems[i].key(), i);
    }
    for (const auto& submission : data->submissions) {
        const std::string key =
            std::to_string(submission.contest_id) + "/" + submission.problem_index;
        data->attempt_counts[key] += 1;
        if (submission.solved()) {
            data->solved_keys.insert(key);
        }
    }
    data->topic_stats = ui::compute_topic_stats(data->submissions, data->problems);
    return data;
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

void start_catalog_load(
    const std::shared_ptr<SharedData>& shared,
    const Config& cfg,
    const std::string& handle,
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
        shared->catalog_loading = true;
        shared->catalog_error.clear();
    }

    if (shared->worker.joinable()) {
        shared->worker.join();
    }

    shared->worker = std::thread([shared, cfg, handle, screen]() {
        try {
            (void)sync_codeforces_data(cfg, handle, SyncOptions{});
            auto catalog = load_catalog_data(handle);
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->catalog = std::move(catalog);
            shared->catalog_loaded = true;
            shared->catalog_error.clear();
            shared->catalog_loading = false;
            shared->worker_active = false;
        } catch (const std::exception& err) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->catalog_error = err.what();
            shared->catalog_loading = false;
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
        shared->catalog_loading = true;
        shared->error.clear();
        shared->recommendation_error.clear();
        shared->catalog_error.clear();
    }

    if (shared->worker.joinable()) {
        shared->worker.join();
    }

    shared->worker = std::thread([shared, cfg, handle, screen]() {
        RatingHistoryResult rating;
        std::string rating_error;
        std::string recommendation_error;
        std::string catalog_error;
        std::optional<RecommendationResult> recommendation;
        std::shared_ptr<const CatalogData> catalog;

        try {
            rating = load_rating_history(cfg, handle, true);
        } catch (const std::exception& err) {
            rating_error = err.what();
        }

        try {
            (void)sync_codeforces_data(cfg, handle, SyncOptions{true});
            (void)sync_all_sessions_from_cached_submissions(cfg, handle);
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

        try {
            catalog = load_catalog_data(handle);
        } catch (const std::exception& err) {
            catalog_error = err.what();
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

            if (catalog) {
                shared->catalog = std::move(catalog);
                shared->catalog_loaded = true;
                shared->catalog_error.clear();
            } else if (!catalog_error.empty()) {
                shared->catalog_error = catalog_error;
            }

            shared->loading = false;
            shared->recommendation_loading = false;
            shared->catalog_loading = false;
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
    Config cfg = global_opts.get_config();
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
    refresh_session_tui_state(cfg, handle, state, true);
    StatusTimer status_timer;
    ScreenInteractive screen = ScreenInteractive::Fullscreen();
    const bool use_color = !global_opts.no_color;
    std::atomic<bool> session_tab_active{false};

    std::jthread session_tick_thread([&](std::stop_token stop) {
        while (!stop.stop_requested()) {
            for (int i = 0; i < 3; ++i) {
                if (stop.stop_requested()) {
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
            if (session_tab_active.load() && !shared->exit_requested.load()) {
                screen.PostEvent(Event::Custom);
            }
        }
    });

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
        return render_tui(state, snapshot, cfg, handle, global_opts.config_path, use_color);
    });

    auto begin_session_start = [&](const Problem& problem) {
        try {
            if (describe_active_session(cfg, handle).has_value()) {
                set_transient_status(
                    state,
                    status_timer,
                    "An active session is running; stop it first in the Session tab"
                );
                return;
            }
        } catch (const std::exception&) {
            // Proceed to the prompt; start_session will surface any real error.
        }
        state.session.start_prompt = true;
        state.session.start_problem = problem;
        if (!cfg.session.last_file.empty()) {
            state.session.start_path = cfg.session.last_file;
        } else {
            state.session.start_path =
                "./" + std::to_string(problem.contest_id) + problem.index + ".cpp";
        }
        clear_status(state, status_timer);
    };

    auto activate_tab = [&](int tab) {
        state.tab = tab;
        state.problem_search_active = false;
        state.settings_edit_active = false;
        session_tab_active.store(state.tab == ui::kTuiTabSession);
        clear_status(state, status_timer);
        if (state.tab == ui::kTuiTabSession) {
            refresh_session_tui_state(cfg, handle, state, true);
            return;
        }
        if (state.tab == ui::kTuiTabRecommendations) {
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
        } else if (state.tab == ui::kTuiTabProblems || state.tab == ui::kTuiTabSubmissions) {
            bool should_load = false;
            {
                std::lock_guard<std::mutex> lock(shared->mutex);
                should_load = !shared->catalog_loaded &&
                    !shared->catalog_loading &&
                    !shared->worker_active;
            }
            if (should_load) {
                start_catalog_load(shared, cfg, handle, &screen);
            }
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
                busy = shared->worker_active || shared->loading ||
                    shared->recommendation_loading || shared->catalog_loading;
            }
            if (!busy && state.status_is_refreshing) {
                clear_status(state, status_timer);
                state.session.history_loaded = false;
            }
            if (state.tab == ui::kTuiTabSession && !state.session.start_prompt &&
                state.session.modal == SessionModal::None &&
                !state.session.snapshot_view_open) {
                refresh_session_tui_state(cfg, handle, state, false);
            }
            return false;
        }

        // Session modal states: start prompt, retention/delete chooser, snapshot viewer.
        if (state.session.start_prompt) {
            if (event == Event::Escape) {
                state.session.start_prompt = false;
                state.session.start_problem.reset();
                state.session.start_path.clear();
                set_transient_status(state, status_timer, "Session start cancelled");
                return true;
            }
            if (event == Event::Return) {
                if (state.session.start_path.empty()) {
                    set_transient_status(state, status_timer, "File path must not be empty");
                    return true;
                }
                std::string started_id;
                try {
                    SessionStartOptions options;
                    if (state.session.start_problem) {
                        options.contest_id = state.session.start_problem->contest_id;
                        options.problem_index = state.session.start_problem->index;
                    }
                    options.file_path = state.session.start_path;
                    const Session session = start_session(cfg, handle, options);
                    started_id = session.id;
                    try {
                        (void)spawn_background_watcher(session.id, global_opts.config_path);
                    } catch (...) {
                        delete_session(session.id);
                        throw;
                    }
                    Config updated = cfg;
                    updated.session.last_file = state.session.start_path;
                    ConfigManager::save(updated, global_opts.config_path);
                    cfg = updated;
                    global_opts.reset_config();
                    state.session.start_prompt = false;
                    state.session.start_problem.reset();
                    state.session.start_path.clear();
                    state.session.review_id.clear();
                    state.session.history_loaded = false;
                    state.session.snapshot_list = {};
                    activate_tab(ui::kTuiTabSession);
                    refresh_session_tui_state(cfg, handle, state, true);
                    set_transient_status(state, status_timer, "Session started: " + started_id);
                } catch (const std::exception& err) {
                    set_transient_status(state, status_timer, std::string("Start failed: ") + err.what());
                }
                return true;
            }
            if (event == Event::Backspace) {
                if (!state.session.start_path.empty()) {
                    state.session.start_path.pop_back();
                }
                return true;
            }
            if (event.is_character()) {
                const std::string ch = event.character();
                if (!ch.empty() && static_cast<unsigned char>(ch[0]) >= 32) {
                    state.session.start_path += ch;
                }
                return true;
            }
            return true;
        }

        if (state.session.snapshot_view_open) {
            auto& session_state = state.session;
            const int visible = session_viewer_visible_lines();
            const int line_count = static_cast<int>(session_state.snapshot_lines.size());
            auto scroll_by = [&](int delta) {
                const int max_scroll = std::max(0, line_count - visible);
                session_state.snapshot_scroll =
                    std::clamp(session_state.snapshot_scroll + delta, 0, max_scroll);
            };
            if (event == Event::Escape || event == Event::Character('q')) {
                session_state.snapshot_view_open = false;
                return true;
            }
            if (event == Event::ArrowUp || event == Event::Character('k')) {
                scroll_by(-1);
                return true;
            }
            if (event == Event::ArrowDown || event == Event::Character('j')) {
                scroll_by(1);
                return true;
            }
            if (event == Event::PageUp) {
                scroll_by(-visible);
                return true;
            }
            if (event == Event::PageDown) {
                scroll_by(visible);
                return true;
            }
            if (event == Event::Home) {
                session_state.snapshot_scroll = 0;
                return true;
            }
            if (event == Event::End) {
                session_state.snapshot_scroll = std::max(0, line_count - visible);
                return true;
            }
            if (event == Event::Character('[') || event == Event::Character(']')) {
                const auto* details = current_session_details(state);
                if (details && !details->snapshots.empty()) {
                    const int delta = event == Event::Character(']') ? 1 : -1;
                    const int next = std::clamp(
                        session_state.snapshot_index + delta,
                        0,
                        static_cast<int>(details->snapshots.size()) - 1
                    );
                    open_snapshot_viewer(state, *details, next, session_state.snapshot_diff);
                }
                return true;
            }
            if (event == Event::Character('d') || event == Event::Character('D')) {
                const auto* details = current_session_details(state);
                if (details && !details->snapshots.empty()) {
                    open_snapshot_viewer(
                        state,
                        *details,
                        session_state.snapshot_index,
                        !session_state.snapshot_diff
                    );
                }
                return true;
            }
            return true;
        }

        if (state.session.modal == SessionModal::SegmentReview) {
            const SessionDetails* details = current_session_details(state);
            const int count = details ? static_cast<int>(details->segments.size()) : 0;
            auto close_modal = [&]() {
                state.session.modal = SessionModal::None;
                state.session.modal_target_id.clear();
            };
            if (event == Event::Escape) {
                close_modal();
                return true;
            }
            if (count <= 0 || details == nullptr) {
                close_modal();
                return true;
            }
            auto move_segment = [&](int delta) {
                state.session.modal_index = std::clamp(
                    state.session.modal_index + delta, 0, count - 1
                );
            };
            if (event == Event::ArrowUp || event == Event::Character('k')) {
                move_segment(-1);
                return true;
            }
            if (event == Event::ArrowDown || event == Event::Character('j')) {
                move_segment(1);
                return true;
            }
            if (event == Event::Home) {
                state.session.modal_index = 0;
                return true;
            }
            if (event == Event::End) {
                state.session.modal_index = count - 1;
                return true;
            }
            state.session.modal_index = std::clamp(state.session.modal_index, 0, count - 1);
            const auto& segment = details->segments[static_cast<std::size_t>(state.session.modal_index)];
            if (event == Event::Character('c') || event == Event::Character('C')) {
                try {
                    confirm_session_segment(cfg, details->session.id, segment.id);
                    refresh_session_tui_state(cfg, handle, state, true);
                    set_transient_status(
                        state, status_timer,
                        "Confirmed segment #" + std::to_string(segment.id)
                    );
                } catch (const std::exception& err) {
                    set_transient_status(state, status_timer, std::string("Confirm failed: ") + err.what());
                }
                return true;
            }
            if (event == Event::Character('u') || event == Event::Character('U')) {
                try {
                    unassign_session_file(cfg, details->session.id, std::nullopt, segment.id);
                    refresh_session_tui_state(cfg, handle, state, true);
                    set_transient_status(
                        state, status_timer,
                        "Unassigned segment #" + std::to_string(segment.id)
                    );
                } catch (const std::exception& err) {
                    set_transient_status(state, status_timer, std::string("Unassign failed: ") + err.what());
                }
                return true;
            }
            if (event == Event::Character('w') || event == Event::Character('W')) {
                if (!state.session.active || !state.session.review_id.empty()) {
                    set_transient_status(state, status_timer, "Switch is only available for an active session");
                    return true;
                }
                if (details->files.size() != 1) {
                    set_transient_status(state, status_timer, "Session tracks multiple files; use CLI session switch --file");
                    return true;
                }
                try {
                    switch_session_segment(
                        cfg,
                        state.session.active->session.id,
                        segment.contest_id,
                        segment.problem_index,
                        segment.label,
                        details->files.front().path
                    );
                    refresh_session_tui_state(cfg, handle, state, true);
                    state.session.modal_index = 0;
                    set_transient_status(
                        state, status_timer,
                        "Switched file to " + tui_segment_label(segment)
                    );
                } catch (const std::exception& err) {
                    set_transient_status(state, status_timer, std::string("Switch failed: ") + err.what());
                }
                return true;
            }
            return true;
        }

        if (state.session.modal != SessionModal::None) {
            const auto labels = session_modal_labels(state.session.modal);
            const int option_count = static_cast<int>(labels.size());
            auto move_modal = [&](int delta) {
                state.session.modal_index = std::clamp(
                    state.session.modal_index + delta,
                    0,
                    std::max(0, option_count - 1)
                );
            };
            if (event == Event::Escape) {
                state.session.modal = SessionModal::None;
                state.session.modal_target_id.clear();
                set_transient_status(state, status_timer, "Cancelled");
                return true;
            }
            if (event == Event::ArrowUp || event == Event::Character('k')) {
                move_modal(-1);
                return true;
            }
            if (event == Event::ArrowDown || event == Event::Character('j')) {
                move_modal(1);
                return true;
            }
            if (event == Event::Home) {
                state.session.modal_index = 0;
                return true;
            }
            if (event == Event::End) {
                state.session.modal_index = std::max(0, option_count - 1);
                return true;
            }
            if (event == Event::Return) {
                const int index = state.session.modal_index;
                const SessionModal modal = state.session.modal;
                const std::string target = state.session.modal_target_id;
                state.session.modal = SessionModal::None;
                state.session.modal_target_id.clear();
                if (modal == SessionModal::DeleteConfirm) {
                    if (index == 1) {
                        try {
                            delete_session(target);
                            if (state.session.review_id == target) {
                                state.session.review_id.clear();
                            }
                            refresh_session_tui_state(cfg, handle, state, true);
                            set_transient_status(state, status_timer, "Session deleted");
                        } catch (const std::exception& err) {
                            set_transient_status(state, status_timer, std::string("Delete failed: ") + err.what());
                        }
                    } else {
                        set_transient_status(state, status_timer, "Cancelled");
                    }
                    return true;
                }
                const auto& choices = modal == SessionModal::StopRetention
                    ? stop_retention_choices()
                    : save_retention_choices();
                if (index < 0 || index >= static_cast<int>(choices.size())) {
                    set_transient_status(state, status_timer, "Cancelled");
                    return true;
                }
                const RetentionMode mode = choices[static_cast<std::size_t>(index)];
                try {
                    if (modal == SessionModal::StopRetention) {
                        (void)stop_session(cfg, handle, target, mode, true);
                        state.session.review_id.clear();
                        state.session.snapshot_list = {};
                        refresh_session_tui_state(cfg, handle, state, true);
                        set_transient_status(
                            state,
                            status_timer,
                            mode == RetentionMode::Delete
                                ? "Session stopped and deleted"
                                : "Session stopped (" + retention_mode_to_string(mode) + ")"
                        );
                    } else {
                        apply_session_retention(cfg, target, mode);
                        refresh_session_tui_state(cfg, handle, state, true);
                        set_transient_status(
                            state,
                            status_timer,
                            "Retention saved: " + retention_mode_to_string(mode)
                        );
                    }
                } catch (const std::exception& err) {
                    set_transient_status(state, status_timer, std::string("Session action failed: ") + err.what());
                }
                return true;
            }
            return true;
        }

        // Modal text editing: problem search and preference editing.
        if (state.tab == ui::kTuiTabProblems && state.problem_search_active) {
            if (event == Event::Escape) {
                state.problem_search_active = false;
                return true;
            }
            if (event == Event::Return) {
                state.problem_search_active = false;
                return true;
            }
            if (event == Event::Backspace) {
                if (!state.problem_query.empty()) {
                    state.problem_query.pop_back();
                }
                return true;
            }
            if (event.is_character()) {
                const std::string ch = event.character();
                if (!ch.empty() && static_cast<unsigned char>(ch[0]) >= 32) {
                    state.problem_query += ch;
                }
                return true;
            }
            return true;
        }

        if (state.tab == ui::kTuiTabSettings && state.settings_edit_active) {
            if (event == Event::Escape) {
                state.settings_edit_active = false;
                return true;
            }
            if (event == Event::Return) {
                const auto keys = preference_keys();
                ui::clamp_list(state.settings_list, keys.size(), static_cast<int>(keys.size()));
                const std::string key = keys[static_cast<std::size_t>(state.settings_list.selected)];
                try {
                    Config updated = cfg;
                    set_preference_value(updated.preferences, key, state.settings_edit_buffer);
                    ConfigManager::save(updated, global_opts.config_path);
                    cfg = updated;
                    global_opts.reset_config();
                    {
                        std::lock_guard<std::mutex> lock(shared->mutex);
                        shared->recommendations_loaded = false;
                    }
                    set_transient_status(state, status_timer, "Saved " + key);
                } catch (const std::exception& err) {
                    set_transient_status(state, status_timer, err.what());
                }
                state.settings_edit_active = false;
                return true;
            }
            if (event == Event::Backspace) {
                if (!state.settings_edit_buffer.empty()) {
                    state.settings_edit_buffer.pop_back();
                }
                return true;
            }
            if (event.is_character()) {
                const std::string ch = event.character();
                if (!ch.empty() && static_cast<unsigned char>(ch[0]) >= 32) {
                    state.settings_edit_buffer += ch;
                }
                return true;
            }
            return true;
        }

        if (!state.status.empty() && !state.status_is_refreshing) {
            clear_status(state, status_timer);
        }

        if (state.show_help) {
            if (event == Event::Character('?') || event == Event::Escape) {
                state.show_help = false;
                return true;
            }
            if (event == Event::Character('q')) {
                screen.Exit();
                return true;
            }
            return true;
        }

        if (event == Event::Character('?')) {
            state.show_help = true;
            clear_status(state, status_timer);
            return true;
        }
        if (event == Event::Character('t') || event == Event::Character('T')) {
            Config updated = cfg;
            updated.preferences.hide_tags = !cfg.preferences.hide_tags;
            try {
                ConfigManager::save(updated, global_opts.config_path);
                cfg = updated;
                global_opts.reset_config();
                set_transient_status(
                    state,
                    status_timer,
                    cfg.preferences.hide_tags ? "Problem tags hidden" : "Problem tags shown"
                );
            } catch (const std::exception& err) {
                set_transient_status(state, status_timer, std::string("Tags toggle failed: ") + err.what());
            }
            return true;
        }
        if (state.tab == ui::kTuiTabSession && !state.session.review_id.empty() &&
            event == Event::Escape) {
            state.session.review_id.clear();
            state.session.snapshot_list = {};
            clear_status(state, status_timer);
            return true;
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
        if (event == Event::Character('4')) {
            activate_tab(ui::kTuiTabProblems);
            return true;
        }
        if (event == Event::Character('5')) {
            activate_tab(ui::kTuiTabSubmissions);
            return true;
        }
        if (event == Event::Character('6')) {
            activate_tab(ui::kTuiTabSession);
            return true;
        }
        if (event == Event::Character('7')) {
            activate_tab(ui::kTuiTabSettings);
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
            if (event == Event::Character('g') || event == Event::Character('G')) {
                const auto problem = selected_recommendation_problem(
                    shared,
                    state.recommendation_list.selected
                );
                if (problem) {
                    begin_session_start(*problem);
                }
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
                        opened ? "Opened problem in browser" : "Could not open browser"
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
                        opened ? "Opened submit page in browser" : "Could not open browser"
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
            return false;
        }

        if (state.tab == ui::kTuiTabProblems) {
            const auto snapshot = take_snapshot(shared);
            if (!snapshot.catalog_loaded || snapshot.catalog->problems.empty()) {
                return false;
            }
            const auto& catalog = *snapshot.catalog;
            const auto matches = ui::filter_problems(
                catalog.problems,
                catalog.solved_keys,
                catalog.attempt_counts,
                state.problem_filter,
                state.problem_query
            );
            const int visible = problems_visible_rows();
            if (event == Event::Character('/')) {
                state.problem_search_active = true;
                clear_status(state, status_timer);
                return true;
            }
            if (event == Event::Character('f')) {
                state.problem_filter = ui::next_problem_filter(state.problem_filter);
                ui::clamp_list(state.problems_list, matches.size(), visible);
                return true;
            }
            if (event == Event::ArrowUp) {
                ui::move_list(state.problems_list, matches.size(), visible, -1);
                return true;
            }
            if (event == Event::ArrowDown) {
                ui::move_list(state.problems_list, matches.size(), visible, 1);
                return true;
            }
            if (event == Event::Home) {
                state.problems_list.selected = 0;
                ui::clamp_list(state.problems_list, matches.size(), visible);
                return true;
            }
            if (event == Event::End) {
                state.problems_list.selected = static_cast<int>(matches.size()) - 1;
                ui::clamp_list(state.problems_list, matches.size(), visible);
                return true;
            }
            if (event == Event::PageUp) {
                ui::move_list(state.problems_list, matches.size(), visible, -visible);
                return true;
            }
            if (event == Event::PageDown) {
                ui::move_list(state.problems_list, matches.size(), visible, visible);
                return true;
            }
            if (event == Event::Character('g') || event == Event::Character('G')) {
                if (!matches.empty()) {
                    ui::clamp_list(state.problems_list, matches.size(), visible);
                    const auto& problem = catalog.problems[
                        matches[static_cast<std::size_t>(state.problems_list.selected)]
                    ];
                    begin_session_start(problem);
                }
                return true;
            }
            if ((event == Event::Character('o') || event == Event::Character('O') ||
                 event == Event::Character('s') || event == Event::Character('S')) &&
                !matches.empty()) {
                ui::clamp_list(state.problems_list, matches.size(), visible);
                const auto& problem = catalog.problems[
                    matches[static_cast<std::size_t>(state.problems_list.selected)]
                ];
                const bool submit = event == Event::Character('s') || event == Event::Character('S');
                const bool opened = ui::open_in_browser(
                    submit ? ui::submit_url(problem) : ui::problem_url(problem)
                );
                set_transient_status(
                    state,
                    status_timer,
                    opened ? (submit ? "Opened submit page in browser" : "Opened problem in browser")
                           : "Could not open browser"
                );
                return true;
            }
            return false;
        }

        if (state.tab == ui::kTuiTabSubmissions) {
            const auto snapshot = take_snapshot(shared);
            if (!snapshot.catalog_loaded) {
                return false;
            }
            const auto& catalog = *snapshot.catalog;
            const auto matches = ui::filter_submissions(
                catalog.submissions,
                state.submission_filter
            );
            const int visible = submissions_visible_rows();
            if (event == Event::Character('f')) {
                state.submission_filter = ui::next_submission_filter(state.submission_filter);
                ui::clamp_list(state.submissions_list, matches.size(), visible);
                return true;
            }
            if (event == Event::ArrowUp) {
                ui::move_list(state.submissions_list, matches.size(), visible, -1);
                return true;
            }
            if (event == Event::ArrowDown) {
                ui::move_list(state.submissions_list, matches.size(), visible, 1);
                return true;
            }
            if (event == Event::Home) {
                state.submissions_list.selected = 0;
                ui::clamp_list(state.submissions_list, matches.size(), visible);
                return true;
            }
            if (event == Event::End) {
                state.submissions_list.selected = static_cast<int>(matches.size()) - 1;
                ui::clamp_list(state.submissions_list, matches.size(), visible);
                return true;
            }
            if (event == Event::PageUp) {
                ui::move_list(state.submissions_list, matches.size(), visible, -visible);
                return true;
            }
            if (event == Event::PageDown) {
                ui::move_list(state.submissions_list, matches.size(), visible, visible);
                return true;
            }
            if ((event == Event::Character('o') || event == Event::Character('O') ||
                 event == Event::Character('s') || event == Event::Character('S')) &&
                !matches.empty()) {
                ui::clamp_list(state.submissions_list, matches.size(), visible);
                const auto& submission = catalog.submissions[
                    matches[static_cast<std::size_t>(state.submissions_list.selected)]
                ];
                Problem problem;
                problem.contest_id = submission.contest_id;
                problem.index = submission.problem_index;
                const bool submit = event == Event::Character('s') || event == Event::Character('S');
                const bool opened = ui::open_in_browser(
                    submit ? ui::submit_url(problem) : ui::problem_url(problem)
                );
                set_transient_status(
                    state,
                    status_timer,
                    opened ? (submit ? "Opened submit page in browser" : "Opened problem in browser")
                           : "Could not open browser"
                );
                return true;
            }
            return false;
        }

        if (state.tab == ui::kTuiTabSession) {
            const SessionDetails* details = current_session_details(state);
            if (details != nullptr) {
                const int snap_count = static_cast<int>(details->snapshots.size());
                const int visible = session_snapshot_visible_rows();
                if (snap_count > 0) {
                    ui::clamp_list(state.session.snapshot_list, details->snapshots.size(), visible);
                }
                if (event == Event::ArrowUp || event == Event::Character('k')) {
                    if (snap_count > 0) {
                        ui::move_list(state.session.snapshot_list, details->snapshots.size(), visible, -1);
                    }
                    return true;
                }
                if (event == Event::ArrowDown || event == Event::Character('j')) {
                    if (snap_count > 0) {
                        ui::move_list(state.session.snapshot_list, details->snapshots.size(), visible, 1);
                    }
                    return true;
                }
                if (event == Event::Home) {
                    state.session.snapshot_list.selected = 0;
                    ui::clamp_list(state.session.snapshot_list, details->snapshots.size(), visible);
                    return true;
                }
                if (event == Event::End) {
                    state.session.snapshot_list.selected = std::max(0, snap_count - 1);
                    ui::clamp_list(state.session.snapshot_list, details->snapshots.size(), visible);
                    return true;
                }
                if (event == Event::PageUp) {
                    if (snap_count > 0) {
                        ui::move_list(state.session.snapshot_list, details->snapshots.size(), visible, -visible);
                    }
                    return true;
                }
                if (event == Event::PageDown) {
                    if (snap_count > 0) {
                        ui::move_list(state.session.snapshot_list, details->snapshots.size(), visible, visible);
                    }
                    return true;
                }
                if (event == Event::Character('v') || event == Event::Character('V') ||
                    event == Event::Return) {
                    if (snap_count == 0) {
                        set_transient_status(state, status_timer, "No snapshots to view");
                    } else {
                        ui::clamp_list(state.session.snapshot_list, details->snapshots.size(), visible);
                        open_snapshot_viewer(
                            state,
                            *details,
                            state.session.snapshot_list.selected,
                            false
                        );
                    }
                    return true;
                }
                if (event == Event::Character('d')) {
                    if (snap_count == 0) {
                        set_transient_status(state, status_timer, "No snapshots to diff");
                    } else {
                        ui::clamp_list(state.session.snapshot_list, details->snapshots.size(), visible);
                        open_snapshot_viewer(
                            state,
                            *details,
                            state.session.snapshot_list.selected,
                            true
                        );
                    }
                    return true;
                }
                if (event == Event::Character('e') || event == Event::Character('E')) {
                    if (!details->segments.empty()) {
                        state.session.modal = SessionModal::SegmentReview;
                        state.session.modal_index = 0;
                        state.session.modal_target_id = details->session.id;
                        clear_status(state, status_timer);
                    } else {
                        set_transient_status(state, status_timer, "No segments to review");
                    }
                    return true;
                }
                if (event == Event::Character('w') || event == Event::Character('W')) {
                    if (state.session.review_id.empty() && state.session.active) {
                        if (details->files.size() == 1 && details->segments.size() > 1) {
                            const int current_seg_id = details->files.front().segment_id.value_or(-1);
                            int current_index = 0;
                            for (int i = 0; i < static_cast<int>(details->segments.size()); ++i) {
                                if (details->segments[static_cast<std::size_t>(i)].id == current_seg_id) {
                                    current_index = i;
                                    break;
                                }
                            }
                            const auto& next_segment = details->segments[
                                static_cast<std::size_t>((current_index + 1) %
                                    static_cast<int>(details->segments.size()))
                            ];
                            try {
                                switch_session_segment(
                                    cfg,
                                    details->session.id,
                                    next_segment.contest_id,
                                    next_segment.problem_index,
                                    next_segment.label,
                                    details->files.front().path
                                );
                                refresh_session_tui_state(cfg, handle, state, false);
                                set_transient_status(
                                    state, status_timer,
                                    "Switched to " + tui_segment_label(next_segment)
                                );
                            } catch (const std::exception& err) {
                                set_transient_status(state, status_timer, std::string("Switch failed: ") + err.what());
                            }
                        } else {
                            set_transient_status(state, status_timer, "Switch requires an active single-file multi-segment session");
                        }
                    } else {
                        set_transient_status(state, status_timer, "Switch is only available for an active session");
                    }
                    return true;
                }
                if (event == Event::Character('x') || event == Event::Character('X')) {
                    if (state.session.review_id.empty() && state.session.active) {
                        state.session.modal = SessionModal::StopRetention;
                        state.session.modal_index = 0;
                        state.session.modal_target_id = state.session.active->session.id;
                        clear_status(state, status_timer);
                    } else {
                        set_transient_status(state, status_timer, "No active session to stop");
                    }
                    return true;
                }
                if (event == Event::Character('m') || event == Event::Character('M')) {
                    if (!state.session.review_id.empty()) {
                        state.session.modal = SessionModal::SaveRetention;
                        state.session.modal_index = 0;
                        state.session.modal_target_id = state.session.review_id;
                        clear_status(state, status_timer);
                    } else {
                        set_transient_status(state, status_timer, "Stop the active session first");
                    }
                    return true;
                }
                if (event == Event::Character('D')) {
                    if (!state.session.review_id.empty()) {
                        state.session.modal = SessionModal::DeleteConfirm;
                        state.session.modal_index = 0;
                        state.session.modal_target_id = state.session.review_id;
                        clear_status(state, status_timer);
                    } else {
                        set_transient_status(state, status_timer, "Stop the active session first");
                    }
                    return true;
                }
                return false;
            }

            // History list view.
            const int visible = session_history_visible_rows();
            if (state.session.history.empty()) {
                return false;
            }
            ui::clamp_list(state.session.history_list, state.session.history.size(), visible);
            if (event == Event::ArrowUp || event == Event::Character('k')) {
                ui::move_list(state.session.history_list, state.session.history.size(), visible, -1);
                return true;
            }
            if (event == Event::ArrowDown || event == Event::Character('j')) {
                ui::move_list(state.session.history_list, state.session.history.size(), visible, 1);
                return true;
            }
            if (event == Event::Home) {
                state.session.history_list.selected = 0;
                ui::clamp_list(state.session.history_list, state.session.history.size(), visible);
                return true;
            }
            if (event == Event::End) {
                state.session.history_list.selected =
                    static_cast<int>(state.session.history.size()) - 1;
                ui::clamp_list(state.session.history_list, state.session.history.size(), visible);
                return true;
            }
            if (event == Event::PageUp) {
                ui::move_list(state.session.history_list, state.session.history.size(), visible, -visible);
                return true;
            }
            if (event == Event::PageDown) {
                ui::move_list(state.session.history_list, state.session.history.size(), visible, visible);
                return true;
            }
            const size_t selected_index = static_cast<std::size_t>(
                std::clamp(
                    state.session.history_list.selected,
                    0,
                    static_cast<int>(state.session.history.size()) - 1
                )
            );
            if (event == Event::Return || event == Event::Character('v') ||
                event == Event::Character('V')) {
                state.session.review_id = state.session.history[selected_index].session.id;
                state.session.snapshot_list = {};
                clear_status(state, status_timer);
                return true;
            }
            if (event == Event::Character('e') || event == Event::Character('E')) {
                state.session.review_id = state.session.history[selected_index].session.id;
                state.session.modal = SessionModal::SegmentReview;
                state.session.modal_index = 0;
                state.session.modal_target_id = state.session.review_id;
                clear_status(state, status_timer);
                return true;
            }
            if (event == Event::Character('m') || event == Event::Character('M')) {
                state.session.modal = SessionModal::SaveRetention;
                state.session.modal_index = 0;
                state.session.modal_target_id = state.session.history[selected_index].session.id;
                clear_status(state, status_timer);
                return true;
            }
            if (event == Event::Character('D')) {
                state.session.modal = SessionModal::DeleteConfirm;
                state.session.modal_index = 0;
                state.session.modal_target_id = state.session.history[selected_index].session.id;
                clear_status(state, status_timer);
                return true;
            }
            return false;
        }

        if (state.tab == ui::kTuiTabSettings) {
            const auto keys = preference_keys();
            const int visible = static_cast<int>(keys.size());
            if (event == Event::ArrowUp) {
                ui::move_list(state.settings_list, keys.size(), visible, -1);
                return true;
            }
            if (event == Event::ArrowDown) {
                ui::move_list(state.settings_list, keys.size(), visible, 1);
                return true;
            }
            if (event == Event::Home) {
                state.settings_list.selected = 0;
                ui::clamp_list(state.settings_list, keys.size(), visible);
                return true;
            }
            if (event == Event::End) {
                state.settings_list.selected = static_cast<int>(keys.size()) - 1;
                ui::clamp_list(state.settings_list, keys.size(), visible);
                return true;
            }
            if (event == Event::Character('e') || event == Event::Character('E') ||
                event == Event::Return) {
                ui::clamp_list(state.settings_list, keys.size(), visible);
                const std::string key = keys[static_cast<std::size_t>(state.settings_list.selected)];
                state.settings_edit_buffer = preference_value_string(cfg.preferences, key);
                state.settings_edit_active = true;
                clear_status(state, status_timer);
                return true;
            }
            return false;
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
