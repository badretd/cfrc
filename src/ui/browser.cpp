// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/ui/browser.hpp"

#include <cstdlib>
#include <string>

namespace cfrc::ui {

std::string problem_url(const Problem& problem) {
    return "https://codeforces.com/problemset/problem/" +
        std::to_string(problem.contest_id) + "/" + problem.index;
}

std::string submit_url(const Problem& problem) {
    return "https://codeforces.com/contest/" +
        std::to_string(problem.contest_id) + "/submit/" + problem.index;
}

bool open_in_browser(const std::string& url) {
    if (url.empty()) {
        return false;
    }
#ifdef _WIN32
    const std::string command = "start \"\" \"" + url + "\"";
#elif defined(__APPLE__)
    const std::string command = "open \"" + url + "\" >/dev/null 2>&1 &";
#else
    const std::string command = "xdg-open \"" + url + "\" >/dev/null 2>&1 &";
#endif
    return std::system(command.c_str()) == 0;
}

} // namespace cfrc::ui
