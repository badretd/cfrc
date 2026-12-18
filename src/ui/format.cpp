// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/ui/format.hpp"

namespace cfrc::ui {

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

} // namespace cfrc::ui
