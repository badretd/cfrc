// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/ui/chart.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace cfrc {

namespace {

constexpr const char* kColorLine = "\x1b[38;5;39m";
constexpr const char* kColorDim = "\x1b[2m";
constexpr const char* kColorReset = "\x1b[0m";

void set_braille_pixel(std::vector<std::vector<unsigned char>>& canvas, int px, int py) {
    if (px < 0 || py < 0) {
        return;
    }
    const int cell_x = px / 2;
    const int cell_y = py / 4;
    if (cell_y < 0 || cell_y >= static_cast<int>(canvas.size()) ||
        cell_x < 0 || cell_x >= static_cast<int>(canvas[cell_y].size())) {
        return;
    }

    const int dot_x = px % 2;
    const int dot_y = py % 4;

    static constexpr unsigned char bits[2][4] = {
        {0x01, 0x02, 0x04, 0x40},
        {0x08, 0x10, 0x20, 0x80},
    };
    canvas[cell_y][cell_x] |= bits[dot_x][dot_y];
}

void draw_braille_line(
    std::vector<std::vector<unsigned char>>& canvas,
    int x0,
    int y0,
    int x1,
    int y1
) {
    const int dx = std::abs(x1 - x0);
    const int sx = x0 < x1 ? 1 : -1;
    const int dy = -std::abs(y1 - y0);
    const int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    int x = x0;
    int y = y0;

    while (true) {
        set_braille_pixel(canvas, x, y);
        if (x == x1 && y == y1) {
            break;
        }
        const int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y += sy;
        }
    }
}

void draw_ascii_line(
    std::vector<std::string>& grid,
    int x0,
    int y0,
    int x1,
    int y1,
    char symbol
) {
    const int dx = std::abs(x1 - x0);
    const int sx = x0 < x1 ? 1 : -1;
    const int dy = -std::abs(y1 - y0);
    const int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    int x = x0;
    int y = y0;

    while (true) {
        if (y >= 0 && y < static_cast<int>(grid.size()) &&
            x >= 0 && x < static_cast<int>(grid[y].size())) {
            grid[y][x] = symbol;
        }
        if (x == x1 && y == y1) {
            break;
        }
        const int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y += sy;
        }
    }
}

std::string right_align(const std::string& text, int width) {
    if (static_cast<int>(text.size()) >= width) {
        return text;
    }
    return std::string(static_cast<std::size_t>(width - static_cast<int>(text.size())), ' ') + text;
}

void place_text(std::string& line, std::size_t column, const std::string& text) {
    if (column + text.size() > line.size()) {
        return;
    }
    line.replace(column, text.size(), text);
}

std::vector<std::string> render_x_labels(
    const std::vector<RatingChange>& history,
    std::size_t prefix_width,
    int chart_width
) {
    std::string labels(prefix_width, ' ');
    labels.append(static_cast<std::size_t>(chart_width), ' ');
    if (history.empty()) {
        return {labels};
    }

    const std::string first = format_contest_date(history.front().update_time_seconds);
    place_text(labels, prefix_width, first);

    if (history.size() > 1) {
        const std::string last = format_contest_date(history.back().update_time_seconds);
        const std::size_t last_col = prefix_width +
            (chart_width > static_cast<int>(last.size())
                ? static_cast<std::size_t>(chart_width) - last.size()
                : 0);
        const bool can_place = last_col < labels.size() && last_col + last.size() <= labels.size() &&
            std::all_of(labels.begin() + static_cast<std::ptrdiff_t>(last_col),
                        labels.begin() + static_cast<std::ptrdiff_t>(last_col + last.size()),
                        [](char ch) { return ch == ' '; });
        if (can_place) {
            place_text(labels, last_col, last);
        }
    }

    if (history.size() > 2) {
        const std::string middle = format_contest_date(history[history.size() / 2].update_time_seconds);
        const std::size_t middle_col = prefix_width +
            (chart_width > static_cast<int>(middle.size())
                ? (static_cast<std::size_t>(chart_width) - middle.size()) / 2
                : 0);
        const bool can_place = middle_col < labels.size() && middle_col + middle.size() <= labels.size() &&
            std::all_of(labels.begin() + static_cast<std::ptrdiff_t>(middle_col),
                        labels.begin() + static_cast<std::ptrdiff_t>(middle_col + middle.size()),
                        [](char ch) { return ch == ' '; });
        if (can_place) {
            place_text(labels, middle_col, middle);
        }
    }

    while (!labels.empty() && labels.back() == ' ') {
        labels.pop_back();
    }
    return {labels};
}

} // namespace

int terminal_width(int fallback) {
#ifdef _WIN32
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) {
        return static_cast<int>(info.srWindow.Right - info.srWindow.Left + 1);
    }
#else
    winsize size{};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col > 0) {
        return static_cast<int>(size.ws_col);
    }
#endif
    if (const char* columns = std::getenv("COLUMNS"); columns != nullptr && columns[0] != '\0') {
        const int value = std::atoi(columns);
        if (value > 0) {
            return value;
        }
    }
    return fallback;
}

bool stdout_is_tty() {
#ifdef _WIN32
    return GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), nullptr) != 0;
#else
    return isatty(STDOUT_FILENO) != 0;
#endif
}

std::vector<std::string> render_rating_graph(
    const std::vector<RatingChange>& history,
    const RatingGraphOptions& options
) {
    if (history.empty()) {
        return {"No rating history to plot."};
    }

    const int total_width = std::clamp(options.width, 30, 200);
    const int height = std::clamp(options.height, 4, 40);

    int min_rating = history.front().new_rating;
    int max_rating = history.front().new_rating;
    for (const auto& change : history) {
        min_rating = std::min(min_rating, change.new_rating);
        max_rating = std::max(max_rating, change.new_rating);
    }

    const int span = max_rating - min_rating;
    const int padding = std::max(50, span / 10);
    const int y_min = std::max(0, min_rating - padding);
    const int y_max = max_rating + padding;

    const int mid_rating = y_min + (y_max - y_min) / 2;
    const std::string top_label = std::to_string(y_max);
    const std::string mid_label = std::to_string(mid_rating);
    const std::string bottom_label = std::to_string(y_min);
    const int label_width = static_cast<int>(
        std::max({top_label.size(), mid_label.size(), bottom_label.size()})
    );

    const int chart_width = std::max(12, total_width - label_width - 3);
    const std::string prefix_pad(static_cast<std::size_t>(label_width + 1), ' ');
    const std::string axis_prefix = " \xE2\x94\x82 "; // " │ "

    std::vector<std::string> chart_rows(static_cast<std::size_t>(height));

    if (options.ascii) {
        std::vector<std::string> grid(
            static_cast<std::size_t>(height),
            std::string(static_cast<std::size_t>(chart_width), ' ')
        );

        auto map_x = [&](std::size_t index) -> int {
            if (history.size() == 1) {
                return (chart_width - 1) / 2;
            }
            const double t = static_cast<double>(index) / static_cast<double>(history.size() - 1);
            return static_cast<int>(std::lround(t * static_cast<double>(chart_width - 1)));
        };
        auto map_y = [&](int rating) -> int {
            const double t = static_cast<double>(rating - y_min) / static_cast<double>(y_max - y_min);
            return static_cast<int>(std::lround((1.0 - t) * static_cast<double>(height - 1)));
        };

        std::vector<std::pair<int, int>> points;
        points.reserve(history.size());
        for (std::size_t i = 0; i < history.size(); ++i) {
            points.emplace_back(map_x(i), map_y(history[i].new_rating));
        }
        for (std::size_t i = 1; i < points.size(); ++i) {
            draw_ascii_line(grid, points[i - 1].first, points[i - 1].second,
                            points[i].first, points[i].second, '#');
        }
        for (const auto& [x, y] : points) {
            if (y >= 0 && y < static_cast<int>(grid.size()) &&
                x >= 0 && x < static_cast<int>(grid[y].size())) {
                grid[y][x] = '*';
            }
        }
        chart_rows = std::move(grid);
    } else {
        std::vector<std::vector<unsigned char>> canvas(
            static_cast<std::size_t>(height),
            std::vector<unsigned char>(static_cast<std::size_t>(chart_width), 0)
        );
        const int pixel_width = chart_width * 2;
        const int pixel_height = height * 4;

        auto map_x = [&](std::size_t index) -> int {
            if (history.size() == 1) {
                return (pixel_width - 1) / 2;
            }
            const double t = static_cast<double>(index) / static_cast<double>(history.size() - 1);
            return static_cast<int>(std::lround(t * static_cast<double>(pixel_width - 1)));
        };
        auto map_y = [&](int rating) -> int {
            const double t = static_cast<double>(rating - y_min) / static_cast<double>(y_max - y_min);
            return static_cast<int>(std::lround((1.0 - t) * static_cast<double>(pixel_height - 1)));
        };

        std::vector<std::pair<int, int>> points;
        points.reserve(history.size());
        for (std::size_t i = 0; i < history.size(); ++i) {
            points.emplace_back(map_x(i), map_y(history[i].new_rating));
        }
        for (std::size_t i = 1; i < points.size(); ++i) {
            draw_braille_line(canvas, points[i - 1].first, points[i - 1].second,
                              points[i].first, points[i].second);
        }
        if (points.size() == 1) {
            set_braille_pixel(canvas, points[0].first, points[0].second);
        }

        for (int row = 0; row < height; ++row) {
            std::string line;
            line.reserve(static_cast<std::size_t>(chart_width) * 3);
            for (int col = 0; col < chart_width; ++col) {
                const unsigned char bits = canvas[static_cast<std::size_t>(row)][static_cast<std::size_t>(col)];
                if (bits == 0) {
                    line.push_back(' ');
                } else {
                    const char32_t codepoint = 0x2800 + static_cast<char32_t>(bits);
                    // UTF-8 encode U+2800..U+28FF.
                    line.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
                    line.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
                    line.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
                }
            }
            const auto end = line.find_last_not_of(' ');
            if (end == std::string::npos) {
                line.clear();
            } else {
                line.erase(end + 1);
            }
            chart_rows[static_cast<std::size_t>(row)] = std::move(line);
        }
    }

    std::vector<std::string> lines;
    lines.reserve(static_cast<std::size_t>(height) + 3);

    for (int row = 0; row < height; ++row) {
        std::string label;
        if (row == 0) {
            label = top_label;
        } else if (row == height / 2) {
            label = mid_label;
        } else if (row == height - 1) {
            label = bottom_label;
        }

        std::string line = right_align(label, label_width);
        if (options.color) {
            line = std::string(kColorDim) + line + kColorReset;
        }
        line += axis_prefix;
        if (options.color) {
            line += kColorLine;
            line += chart_rows[static_cast<std::size_t>(row)];
            line += kColorReset;
        } else {
            line += chart_rows[static_cast<std::size_t>(row)];
        }
        lines.push_back(std::move(line));
    }

    {
        std::string axis_line(static_cast<std::size_t>(label_width), ' ');
        axis_line += " \xE2\x94\x94"; // " └"
        axis_line.append(static_cast<std::size_t>(chart_width), '-');
        if (options.color) {
            axis_line = std::string(kColorDim) + axis_line + kColorReset;
        }
        lines.push_back(std::move(axis_line));
    }

    for (auto& label_line : render_x_labels(history, static_cast<std::size_t>(label_width + 3), chart_width)) {
        if (options.color) {
            label_line = std::string(kColorDim) + label_line + kColorReset;
        }
        lines.push_back(std::move(label_line));
    }

    return lines;
}

} // namespace cfrc
