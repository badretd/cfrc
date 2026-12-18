#include "cfrc/app.hpp"
#include "cfrc/commands.hpp"
#include <CLI/CLI.hpp>
#include <spdlog/spdlog.h>

namespace cfrc {

int run_app(int argc, char** argv) {
    CLI::App app{"Codeforces recommendations CLI", "cfrc"};
    app.set_version_flag("-V,--version", "0.1.0");
    app.require_subcommand(1);

    GlobalOptions global_opts;
    app.add_flag("-v,--verbose", global_opts.verbose, "Show logs");
    app.set_config("-c,--config", "", "Config file path");

    app.parse_complete_callback([&app, &global_opts]() {
        if (global_opts.verbose) {
            spdlog::set_level(spdlog::level::debug);
        } else {
            spdlog::set_level(spdlog::level::info);
        }
        if (auto* cfg_opt = app.get_config_ptr(); cfg_opt && *cfg_opt) {
            global_opts.config_path = cfg_opt->as<std::string>();
        }
    });

    setup_init_command(app, global_opts);

    CLI11_PARSE(app, argc, argv);
    return 0;
}

} // namespace cfrc

