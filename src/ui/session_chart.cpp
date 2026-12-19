// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/ui/session_chart.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace cfrc {

namespace {

constexpr const char* kColorGreen = "\x1b[32m";
constexpr const char* kColorRed = "\x1b[31m";
constexpr const char* kColorYellow = "\x1b[33m";
constexpr const char* kColorCyan = "\x1b[36m";
constexpr const char* kColorReset = "\x1b[0m";

std::string format_hm(std::int64_t seconds) {
    if (seconds <= 0) {
        return "--:--";
    }
    const auto sys_time = std::chrono::system_clock::time_point{std::chrono::seconds{seconds}};
    const auto day_point = std::chrono::floor<std::chrono::days>(sys_time);
    const std::chrono::hh_mm_ss time{sys_time - day_point};
    std::ostringstream out;
    out << std::setfill('0') << std::setw(2) << time.hours().count() << ':'
        << std::setw(2) << time.minutes().count();
    return out.str();
}

std::string verdict_color(const std::string& verdict) {
    if (verdict == "OK") {
        return kColorGreen;
    }
    if (verdict.rfind("WRONG", 0) == 0 || verdict.rfind("TIME", 0) == 0 ||
        verdict.rfind("MEMORY", 0) == 0 || verdict.rfind("RUNTIME", 0) == 0 ||
        verdict.rfind("COMPILATION", 0) == 0 || verdict.rfind("IDLENESS", 0) == 0) {
        return kColorRed;
    }
    return kColorYellow;
}

} // namespace

std::vector<std::string> render_session_timeline(
    const SessionTimeline& timeline,
    const SessionChartOptions& options
) {
    const int columns = std::clamp(options.width - 7, 12, 120);
    const int height = std::clamp(options.height, 1, 10);
    const bool ascii = options.ascii;
    const bool color = options.color;

    const std::int64_t started = timeline.started_at;
    const std::int64_t ended = std::max(timeline.ended_at, started);
    const std::int64_t duration = std::max<std::int64_t>(1, ended - started);

    struct ColumnData {
        int edits = 0;
        int lines = 0;
        int chars = 0;
    };
    std::vector<ColumnData> data(static_cast<std::size_t>(columns));
    if (!timeline.buckets.empty()) {
        const std::size_t bucket_count = timeline.buckets.size();
        if (bucket_count <= static_cast<std::size_t>(columns)) {
            for (std::size_t col = 0; col < static_cast<std::size_t>(columns); ++col) {
                const std::size_t index =
                    col * bucket_count / static_cast<std::size_t>(columns);
                const auto& bucket = timeline.buckets[index];
                data[col].edits = bucket.edits;
                data[col].lines = bucket.added_lines + bucket.removed_lines;
                data[col].chars = bucket.changed_chars;
            }
        } else {
            for (std::size_t col = 0; col < static_cast<std::size_t>(columns); ++col) {
                const std::size_t begin = col * bucket_count / static_cast<std::size_t>(columns);
                const std::size_t end =
                    (col + 1) * bucket_count / static_cast<std::size_t>(columns);
                for (std::size_t i = begin; i < end; ++i) {
                    const auto& bucket = timeline.buckets[i];
                    data[col].edits += bucket.edits;
                    data[col].lines += bucket.added_lines + bucket.removed_lines;
                    data[col].chars += bucket.changed_chars;
                }
            }
        }
    }
    int max_value = 0;
    for (const auto& col : data) {
        max_value = std::max(max_value, col.edits);
    }
    if (max_value <= 0) {
        // Sessions with no edits can still show submission/snapshot markers.
        max_value = 1;
    }

    auto column_for_time = [&](std::int64_t ts) -> int {
        if (ts <= started) {
            return 0;
        }
        if (ts >= ended) {
            return columns - 1;
        }
        const long double ratio =
            static_cast<long double>(ts - started) / static_cast<long double>(duration);
        return std::clamp(
            static_cast<int>(std::floor(ratio * static_cast<long double>(columns))),
            0,
            columns - 1
        );
    };

    std::map<int, std::vector<const SessionMarker*>> submissions_by_col;
    for (const auto& marker : timeline.submissions) {
        submissions_by_col[column_for_time(marker.timestamp)].push_back(&marker);
    }
    std::map<int, std::vector<const SessionMarker*>> snapshots_by_col;
    for (const auto& marker : timeline.snapshots) {
        snapshots_by_col[column_for_time(marker.timestamp)].push_back(&marker);
    }

    const std::string axis_vertical = ascii ? "|" : "\xE2\x94\x82"; // │
    const std::string axis_corner = ascii ? "+" : "\xE2\x94\x94";   // └
    const std::string axis_horizontal = ascii ? "-" : "\xE2\x94\x80"; // ─
    static const std::vector<std::string> kUnicodeBlocks = {
        " ", "\xE2\x96\x81", "\xE2\x96\x82", "\xE2\x96\x83", "\xE2\x96\x84",
        "\xE2\x96\x85", "\xE2\x96\x86", "\xE2\x96\x87", "\xE2\x96\x88"
    };

    std::vector<std::string> lines;
    lines.reserve(static_cast<std::size_t>(height + 8));

    for (int row = 0; row < height; ++row) {
        std::string label;
        if (row == 0) {
            const std::string max_text = std::to_string(max_value);
            label = std::string(static_cast<std::size_t>(std::max(0, 5 - static_cast<int>(max_text.size()))), ' ')
                + max_text;
        } else {
            label = std::string(5, ' ');
        }
        std::string line = label + " " + axis_vertical;
        const int row_from_bottom = height - 1 - row;
        for (int col = 0; col < columns; ++col) {
            const int value = data[static_cast<std::size_t>(col)].edits;
            const double units = static_cast<double>(value) / max_value * height * 8.0;
            const int base = row_from_bottom * 8;
            if (value <= 0 || units <= base) {
                line += ' ';
            } else if (ascii) {
                line += units >= base + 4 ? '#' : '+';
            } else {
                const int level = std::clamp(
                    static_cast<int>(std::lround(units - base)),
                    0,
                    8
                );
                line += kUnicodeBlocks[static_cast<std::size_t>(level)];
            }
        }
        lines.push_back(std::move(line));
    }

    lines.push_back(std::string(6, ' ') + axis_corner + axis_horizontal);

    auto render_marker_lane = [&](const std::string& label,
                                  const std::map<int, std::vector<const SessionMarker*>>& markers,
                                  bool submissions_lane) {
        if (markers.empty()) {
            return;
        }
        std::string line = label;
        if (label.size() < 7) {
            line.append(7 - label.size(), ' ');
        }
        for (int col = 0; col < columns; ++col) {
            const auto it = markers.find(col);
            if (it == markers.end()) {
                line += ' ';
                continue;
            }
            const std::string symbol = submissions_lane
                ? (ascii ? "^" : "\xE2\x96\xB2")
                : (ascii ? "*" : "\xE2\x97\x86");
            if (color) {
                const std::string tint = submissions_lane
                    ? verdict_color(it->second.front()->label)
                    : kColorCyan;
                line += tint + symbol + kColorReset;
            } else {
                line += symbol;
            }
        }
        lines.push_back(std::move(line));
    };

    render_marker_lane("sub", submissions_by_col, true);
    render_marker_lane("snap", snapshots_by_col, false);

    std::string x_labels(6, ' ');
    x_labels += format_hm(started);
    const std::string end_label = format_hm(ended);
    const int end_column = 6 + columns - static_cast<int>(end_label.size());
    if (end_column > static_cast<int>(x_labels.size())) {
        x_labels.append(static_cast<std::size_t>(end_column - static_cast<int>(x_labels.size())), ' ');
    }
    x_labels += end_label;
    lines.push_back(std::move(x_labels));

    return lines;
}

} // namespace cfrc
