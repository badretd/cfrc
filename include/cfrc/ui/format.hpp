// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <string>

namespace cfrc::ui {

std::string format_delta(int delta);
std::string pad_right(std::string value, std::size_t width);
std::string pad_left(std::string value, std::size_t width);
std::string truncate_text(std::string value, std::size_t width);

} // namespace cfrc::ui
