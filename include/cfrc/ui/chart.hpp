// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/rating.hpp"

#include <string>
#include <vector>

namespace cfrc {

struct RatingGraphOptions {
    int width = 80;   // total terminal columns including labels
    int height = 12;  // chart rows
    bool ascii = false;
    bool color = false;
};

/// Renders a terminal line graph for rating history.
/// Uses Unicode Braille by default with an ASCII fallback.
std::vector<std::string> render_rating_graph(
    const std::vector<RatingChange>& history,
    const RatingGraphOptions& options
);

/// Returns current terminal width, or `fallback` when unavailable.
int terminal_width(int fallback = 80);

/// Returns true when stdout is attached to an interactive terminal.
bool stdout_is_tty();

} // namespace cfrc
