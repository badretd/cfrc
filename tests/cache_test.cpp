// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include "cfrc/domain/rating.hpp"
#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/services/rating_service.hpp"
#include "helpers/test_env.hpp"

#include <filesystem>
#include <string>
#include <vector>

using namespace cfrc_test;

TEST_CASE("Rating cache roundtrip, corruption and stale fallback", "[rating][cache]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";

    const std::vector<cfrc::RatingChange> history = {
        {1, "Round 1", 100, 1600000000, 1500, 1600},
        {2, "Round 2", 50, 1601000000, 1600, 1540},
    };
    const std::string api_url = "http://127.0.0.1:1";
    const cfrc::RatingCacheEntry entry{"tourist", api_url, cfrc::unix_now(), history};
    cfrc::save_rating_cache(entry, cache_dir);

    const auto loaded = cfrc::load_rating_cache("tourist", cache_dir);
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->handle == "tourist");
    REQUIRE(loaded->api_url == api_url);
    REQUIRE(loaded->contests == history);
    REQUIRE(loaded->fetched_at == entry.fetched_at);
    REQUIRE_FALSE(fs::exists(cfrc::rating_cache_path("tourist", cache_dir).string() + ".tmp"));

    ScopedEnv scoped_cache("CFRC_CACHE_DIR", cache_dir.string().c_str());
    cfrc::Config cfg;
    cfg.api_url = api_url;
    cfg.api_timeout_seconds = 1;
    cfg.api_retries = 0;

    // Fresh cache is used without hitting the network.
    const auto fresh = cfrc::load_rating_history(cfg, "tourist", false, 3600);
    REQUIRE(fresh.from_cache);
    REQUIRE_FALSE(fresh.stale);
    REQUIRE(fresh.contests == history);

    // Forced refresh fails against unreachable API and returns stale cache.
    const auto stale = cfrc::load_rating_history(cfg, "tourist", true, 3600);
    REQUIRE(stale.from_cache);
    REQUIRE(stale.stale);
    REQUIRE(stale.contests == history);

    // Corrupted cache is ignored and treated as missing.
    const auto path = cfrc::rating_cache_path("tourist", cache_dir);
    write_file(path, "{not valid json");
    REQUIRE_FALSE(cfrc::load_rating_cache("tourist", cache_dir).has_value());

    // Outdated cache format is ignored.
    write_file(path, R"({"version":1,"handle":"tourist","fetched_at":1797595869,
        "contests":[{"contest_id":1,"contest_name":"First","rank":1,"timestamp":1600000000,
        "old_rating":1500,"new_rating":1600}]})");
    REQUIRE_FALSE(cfrc::load_rating_cache("tourist", cache_dir).has_value());
}
