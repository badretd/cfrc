// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/ui/commands.hpp"

namespace cfrc {

void run_tui(const GlobalOptions& global_opts, bool force_refresh = false);
void setup_tui_command(CLI::App& app, const GlobalOptions& global_opts);

} // namespace cfrc
