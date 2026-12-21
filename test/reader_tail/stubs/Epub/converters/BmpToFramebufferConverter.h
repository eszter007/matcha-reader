#pragma once

#include <string>

struct BmpToFramebufferConverter {
  static bool isMonochromeStatic(const std::string& path) { return path.find("mono") != std::string::npos; }
};
