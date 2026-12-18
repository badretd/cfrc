#include <catch2/catch_test_macros.hpp>
#include "cfrc/app.hpp"

TEST_CASE("Test version", "[cli]") {
    const char* argv[] = {"cfrc", "--version"};
    REQUIRE(cfrc::run_app(2, const_cast<char**>(argv)) == 0);
}

