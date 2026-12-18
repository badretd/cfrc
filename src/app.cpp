#include "cfrc/app.hpp"
#include "cfrc/commands.hpp"
#include "cfrc/config.hpp"
#include <CLI/CLI.hpp>
#include <spdlog/spdlog.h>

namespace cfrc {

int run_app(int argc, char** argv) {
    CLI::App app{"Codeforces recommendations CLI", "cfrc"};
    app.set_version_flag("-V,--version", "0.1.0");
    app.require_subcommand(1);

    GlobalOptions global_opts;
    app.add_flag("-v,--verbose", global_opts.verbose, "Show debug logs");
    app.add_option("-c,--config", global_opts.config_path, "Config file path")->type_name("FILE");

    app.parse_complete_callback([&global_opts]() {
        if (global_opts.verbose) {
            spdlog::set_level(spdlog::level::debug);
        } else {
            spdlog::set_level(spdlog::level::info);
        }

        const auto& cfg = global_opts.get_config();
        spdlog::debug("Resolved config path: {}", global_opts.config_path);
        spdlog::debug(
            "Config loaded: api_url='{}', handle={}, timezone='{}'",
            cfg.api_url,
            cfg.handle.value_or("<unset>"),
            cfg.timezone
        );
    });

    setup_init_command(app, global_opts);

    CLI11_PARSE(app, argc, argv);
    return 0;
}

} // namespace cfrc
