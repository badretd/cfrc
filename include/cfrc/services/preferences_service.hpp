// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/preferences.hpp"

#include <string>
#include <vector>

namespace cfrc {

std::vector<std::string> preference_keys();
std::string preference_value_string(const UserPreferences& prefs, const std::string& key);
void set_preference_value(
    UserPreferences& prefs,
    const std::string& key,
    const std::string& value
);

} // namespace cfrc
