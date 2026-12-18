#include "cfrc/app.hpp"
#include <spdlog/spdlog.h>
#include <exception>

int main(int argc, char** argv) {
    try {
        return cfrc::run_app(argc, argv);
    } catch (const std::exception& ex) {
        spdlog::critical("Critical error: {}", ex.what());
        return 1;
    }
}

