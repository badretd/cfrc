#pragma once
#include <CLI/CLI.hpp>
#include <string>

namespace cfrc {

struct GlobalOptions {
  bool verbose = false;
  std::string config_path;
};

void setup_init_command(CLI::App& app, const GlobalOptions& global_opts);
} // namespace cfrc

