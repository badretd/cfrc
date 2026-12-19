// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/session.hpp"

#include <string>
#include <vector>

namespace cfrc {

struct SessionChartOptions {
    int width = 80;
    int height = 4;
    bool ascii = false;
    bool color = false;
};

/// Renders a terminal activity timeline for a session, with submission and
/// snapshot marker lanes. Uses Unicode block/marker glyphs by default or ASCII.
std::vector<std::string> render_session_timeline(
    const SessionTimeline& timeline,
    const SessionChartOptions& options = {}
);

} // namespace cfrc
