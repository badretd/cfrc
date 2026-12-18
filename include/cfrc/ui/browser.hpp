#pragma once

#include "cfrc/domain/data.hpp"

#include <string>

namespace cfrc::ui {

std::string problem_url(const Problem& problem);
std::string submit_url(const Problem& problem);

/// Opens a URL in the system browser. Returns false if launching failed.
bool open_in_browser(const std::string& url);

} // namespace cfrc::ui
