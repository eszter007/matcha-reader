#pragma once

#include <string>

namespace bookinsights {
inline std::string insightsPath;
inline void followMove(const std::string&, const std::string& to) { insightsPath = to; }
}  // namespace bookinsights
