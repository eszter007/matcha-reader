#pragma once

#include <string>

namespace FsHelpers {
inline bool hasBmpExtension(const std::string& path) { return path.ends_with(".bmp"); }
}  // namespace FsHelpers
