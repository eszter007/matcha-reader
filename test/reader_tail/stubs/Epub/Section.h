#pragma once

#include <memory>

#include "Page.h"
#include "ReaderRenderSpec.h"

class Epub;

class Section {
 public:
  Section(const std::shared_ptr<Epub>&, const int spine, GfxRenderer&) : spine(spine) {}
  uint16_t pageCount = 0;
  int currentPage = 0;
  bool loadSectionFile(const ReaderRenderSpec&) {
    const auto found = fake.pagesOnCard.find(spine);
    if (found == fake.pagesOnCard.end()) return false;
    pageCount = static_cast<uint16_t>(found->second);
    return true;
  }
  std::unique_ptr<Page> loadPageAt(const int page) const { return std::make_unique<Page>(spine, page); }
  std::unique_ptr<Page> loadPage(const int page) const { return loadPageAt(page); }

 private:
  int spine;
};
