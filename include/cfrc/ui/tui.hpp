#pragma once

#include "cfrc/ui/commands.hpp"

namespace cfrc {

void run_tui(const GlobalOptions& global_opts, bool force_refresh = false);
void setup_tui_command(CLI::App& app, const GlobalOptions& global_opts);

} // namespace cfrc
