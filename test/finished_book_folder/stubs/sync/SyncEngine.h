#pragma once

#include <string>

namespace syncEngine {
inline std::string sleepBook;
inline void sleepBookMoved(const std::string&, const std::string& to) { sleepBook = to; }
}  // namespace syncEngine
