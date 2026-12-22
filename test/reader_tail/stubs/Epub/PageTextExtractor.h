#pragma once

#include <string>

#include "VerticalParsedText.h"

struct PageTextExtractor {
  static std::string fromVerticalPage(const VerticalPage&, int) { return "x"; }
};
