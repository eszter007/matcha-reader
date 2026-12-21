#pragma once

#include <memory>

#include "Page.h"

class Section {
 public:
  uint16_t pageCount = 10;
  int currentPage = 0;
  std::unique_ptr<Page> loadPageAt(const int page) const { return std::make_unique<Page>(Page{page}); }
  std::unique_ptr<Page> loadPage(const int page) const { return loadPageAt(page); }
};
