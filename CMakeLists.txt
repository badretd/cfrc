cmake_minimum_required(VERSION 3.20)
project(cfrc VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(FetchContent)

FetchContent_Declare(
    cli11
    GIT_REPOSITORY https://github.com/CLIUtils/CLI11.git
    GIT_TAG v2.4.2
)

FetchContent_Declare(
    spdlog
    GIT_REPOSITORY https://github.com/gabime/spdlog.git
    GIT_TAG v1.15.3
)

FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.6.0
)

FetchContent_Declare(
    cpr
    GIT_REPOSITORY https://github.com/libcpr/cpr.git
    GIT_TAG 1.10.5
)
FetchContent_MakeAvailable(cpr)

FetchContent_Declare(
    json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.11.3
)

FetchContent_Declare(
    tomlplusplus
    GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git
    GIT_TAG        v3.4.0
)

FetchContent_Declare(
    ftxui
    GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI.git
    GIT_TAG        v5.0.0
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(cli11 spdlog Catch2 tomlplusplus json ftxui)

find_package(SQLite3 QUIET)
if(TARGET SQLite3::SQLite3)
    set(CFRC_SQLITE3_TARGET SQLite3::SQLite3)
elseif(TARGET SQLite::SQLite3)
    set(CFRC_SQLITE3_TARGET SQLite::SQLite3)
else()
    FetchContent_Declare(
        sqlite3
        URL https://www.sqlite.org/2024/sqlite-amalgamation-3450100.zip
        URL_HASH SHA256=5592243caf28b2cdef41e6ab58d25d653dfc53deded8450eb66072c929f030c4
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(sqlite3)
    file(GLOB_RECURSE CFRC_SQLITE3_SOURCE "${sqlite3_SOURCE_DIR}/sqlite3.c")
    if(NOT CFRC_SQLITE3_SOURCE)
        message(FATAL_ERROR "SQLite3 amalgamation download did not contain sqlite3.c")
    endif()
    list(GET CFRC_SQLITE3_SOURCE 0 CFRC_SQLITE3_SOURCE_FILE)
    get_filename_component(CFRC_SQLITE3_SOURCE_DIR "${CFRC_SQLITE3_SOURCE_FILE}" DIRECTORY)
    add_library(cfrc_sqlite3 STATIC "${CFRC_SQLITE3_SOURCE_FILE}")
    target_include_directories(cfrc_sqlite3 PUBLIC "${CFRC_SQLITE3_SOURCE_DIR}")
    target_compile_definitions(cfrc_sqlite3 PRIVATE SQLITE_THREADSAFE=1)
    target_compile_options(cfrc_sqlite3 PRIVATE
        $<$<C_COMPILER_ID:GNU,Clang,AppleClang>:-O1>
        $<$<C_COMPILER_ID:MSVC>:/O1>
    )
    set(CFRC_SQLITE3_TARGET cfrc_sqlite3)
endif()

add_library(cfrc_core STATIC
    src/domain/feedback.cpp
    src/domain/preferences.cpp
    src/domain/rating.cpp
    src/domain/recommendation.cpp
    src/domain/session.cpp
    src/domain/session_detect.cpp
    src/infra/cache.cpp
    src/infra/codeforces.cpp
    src/infra/config.cpp
    src/infra/database.cpp
    src/infra/env.cpp
    src/infra/file_watcher.cpp
    src/services/data_service.cpp
    src/services/feedback_service.cpp
    src/services/preferences_service.cpp
    src/services/profile_builder.cpp
    src/services/rating_service.cpp
    src/services/recommendation_service.cpp
    src/services/session_service.cpp
    src/services/sync_service.cpp
)
target_include_directories(cfrc_core PUBLIC include)
if(WIN32)
    target_compile_definitions(cfrc_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
target_link_libraries(cfrc_core PUBLIC
    spdlog::spdlog
    cpr::cpr
    nlohmann_json::nlohmann_json
    tomlplusplus::tomlplusplus
    ${CFRC_SQLITE3_TARGET}
)

add_library(cfrc_ui STATIC
    src/app.cpp
    src/ui/browser.cpp
    src/ui/chart.cpp
    src/ui/commands.cpp
    src/ui/config_commands.cpp
    src/ui/data_commands.cpp
    src/ui/feedback_commands.cpp
    src/ui/format.cpp
    src/ui/preferences_commands.cpp
    src/ui/session_chart.cpp
    src/ui/session_commands.cpp
    src/ui/tui.cpp
    src/ui/tui_model.cpp
)
target_compile_definitions(cfrc_ui PRIVATE CFRC_VERSION="${PROJECT_VERSION}")
target_link_libraries(cfrc_ui PUBLIC cfrc_core CLI11::CLI11)
target_link_libraries(cfrc_ui PRIVATE
    ftxui::screen
    ftxui::dom
    ftxui::component
    spdlog::spdlog
    nlohmann_json::nlohmann_json
)

add_executable(cfrc src/main.cpp)
target_link_libraries(cfrc PRIVATE cfrc_ui)

include(GNUInstallDirs)
install(TARGETS cfrc RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES README.md LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(DIRECTORY docs/ DESTINATION ${CMAKE_INSTALL_DOCDIR})

enable_testing()
add_executable(unit_tests
    tests/cache_test.cpp
    tests/cli_test.cpp
    tests/config_test.cpp
    tests/data_test.cpp
    tests/feedback_test.cpp
    tests/rating_test.cpp
    tests/recommendation_test.cpp
    tests/session_test.cpp
    tests/sync_test.cpp
    tests/tui_model_test.cpp
)
target_link_libraries(unit_tests PRIVATE cfrc_ui Catch2::Catch2WithMain)
add_test(NAME CoreTests COMMAND unit_tests)
