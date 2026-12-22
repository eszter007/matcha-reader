#pragma once

#include <Epub.h>

#include <string>
#include <utility>
#include <vector>

// The ids in a chapter's HTML that the table of contents links to.
inline std::vector<std::string> tocAnchorsOf(Epub& epub, const int spineIndex) {
  std::vector<std::string> anchors;
  const int first = epub.getTocIndexForSpineIndex(spineIndex);
  if (first < 0) return anchors;
  anchors.reserve(8);  // most chapters have one or a few
  for (int i = first; i < epub.getTocItemsCount(); i++) {
    auto entry = epub.getTocItem(i);
    if (entry.spineIndex != spineIndex) break;
    if (!entry.anchor.empty()) anchors.push_back(std::move(entry.anchor));
  }
  return anchors;
}
