#pragma once
#include <BufferedFile.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "FootnoteEntry.h"
#include "PageLink.h"
#include "blocks/ImageBlock.h"
#include "blocks/TextBlock.h"

enum PageElementTag : uint8_t {
  TAG_PageLine = 1,
  TAG_PageImage = 2,
  TAG_PageHorizontalRule = 3,
  TAG_PageBox = 4,
};

// represents something that has been added to a page
class PageElement {
 public:
  int16_t xPos;
  int16_t yPos;
  explicit PageElement(const int16_t xPos, const int16_t yPos) : xPos(xPos), yPos(yPos) {}
  virtual ~PageElement() = default;
  virtual void render(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) = 0;
  // Write errors are reported by the writer's flush(), not by the return value.
  virtual bool serialize(serialization::BufferedFileWriter& file) = 0;
  virtual PageElementTag getTag() const = 0;  // Add type identification
};

// a line from a block element
class PageLine final : public PageElement {
  std::unique_ptr<TextBlock> block;

 public:
  PageLine(std::unique_ptr<TextBlock> block, const int16_t xPos, const int16_t yPos)
      : PageElement(xPos, yPos), block(std::move(block)) {}
  const TextBlock* getBlock() const { return block.get(); }
  void render(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) override;
  bool serialize(serialization::BufferedFileWriter& file) override;
  PageElementTag getTag() const override { return TAG_PageLine; }
  static std::unique_ptr<PageLine> deserialize(HalFile& file, bool* lowMemory = nullptr);
};

// New PageImage class
class PageImage final : public PageElement {
  std::unique_ptr<ImageBlock> imageBlock;

 public:
  PageImage(std::unique_ptr<ImageBlock> block, const int16_t xPos, const int16_t yPos)
      : PageElement(xPos, yPos), imageBlock(std::move(block)) {}
  void render(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) override;
  bool serialize(serialization::BufferedFileWriter& file) override;
  PageElementTag getTag() const override { return TAG_PageImage; }
  static std::unique_ptr<PageImage> deserialize(HalFile& file, bool* lowMemory = nullptr);
  const ImageBlock& getImageBlock() const { return *imageBlock; }
};

class PageHorizontalRule final : public PageElement {
  uint16_t width;
  uint8_t thickness;

 public:
  PageHorizontalRule(uint16_t width, uint8_t thickness, const int16_t xPos, const int16_t yPos)
      : PageElement(xPos, yPos), width(width), thickness(thickness) {}

  void render(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) override;
  bool serialize(serialization::BufferedFileWriter& file) override;
  PageElementTag getTag() const override { return TAG_PageHorizontalRule; }
  static std::unique_ptr<PageHorizontalRule> deserialize(HalFile& file, bool* lowMemory = nullptr);
};

// Border rectangle for a boxed (kakomi) block -- a block element whose CSS defines borders.
// `edges` uses CssStyle::BORDER_* bits (TOP/RIGHT/BOTTOM/LEFT); a box split across a page
// boundary omits the edge at the seam (half-open, print style).
class PageBox final : public PageElement {
  int16_t width;
  int16_t height;
  // One CssStyle border spec per side (top, right, bottom, left): that side's edge bit, line style
  // and 1..4px width, or 0 for no line.
  uint8_t sides[4];
  // Fill under the box, for a panel block: FILL_BLACK under an inverted block's white glyphs,
  // FILL_LIGHT_GRAY under a shaded block's black ones. The page's elements render in insertion
  // order, so a filled box is pushed immediately BEFORE the line it sits behind.
  uint8_t fill;

 public:
  static constexpr uint8_t FILL_NONE = 0;
  static constexpr uint8_t FILL_BLACK = 1;
  static constexpr uint8_t FILL_LIGHT_GRAY = 2;
  // One style for every edge in borderSpec's mask: table cells and panels.
  PageBox(int16_t width, int16_t height, uint8_t borderSpec, int16_t xPos, int16_t yPos, uint8_t fill = FILL_NONE);
  PageBox(const int16_t width, const int16_t height, const uint8_t (&sideSpecs)[4], const int16_t xPos,
          const int16_t yPos)
      : PageElement(xPos, yPos), width(width), height(height), sides{}, fill(FILL_NONE) {
    for (size_t i = 0; i < 4; ++i) sides[i] = sideSpecs[i];
  }
  [[nodiscard]] uint8_t fillKind() const { return fill; }

  // Grow the panel downward, to take in the block's bottom padding once the last line is known.
  void extendHeight(const int16_t extraPixels) { height = static_cast<int16_t>(height + extraPixels); }

  void render(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) override;
  bool serialize(serialization::BufferedFileWriter& file) override;
  PageElementTag getTag() const override { return TAG_PageBox; }
  int16_t getWidth() const { return width; }
  static std::unique_ptr<PageBox> deserialize(HalFile& file, bool* lowMemory = nullptr);
};

class Page {
 public:
  // the list of block index and line numbers on this page
  std::vector<std::unique_ptr<PageElement>> elements;
  std::vector<FootnoteEntry> footnotes;
  static constexpr uint16_t MAX_FOOTNOTES_PER_PAGE = 16;
  std::vector<PageLink> links;

  // Zero-based visible-codepoint offset where this page starts. Not part of the serialized page
  // body (it lives in the section's visible-offset LUT); Section::loadPage* fills it in from the
  // build LUT or the on-disk LUT while the page file is already open, so the reader can persist
  // progress without a second section-file open per page turn.
  uint32_t visibleTextOffset = 0;

  void addFootnote(const char* number, const char* href, const uint16_t reference = 0) {
    if (footnotes.size() >= MAX_FOOTNOTES_PER_PAGE) return;  // Cap per-page footnotes
    FootnoteEntry entry;
    strncpy(entry.number, number, sizeof(entry.number) - 1);
    entry.number[sizeof(entry.number) - 1] = '\0';
    entry.href.assign(href, strnlen(href, FOOTNOTE_HREF_LEN - 1));
    entry.reference = reference;
    footnotes.push_back(std::move(entry));
  }

  bool addLink(const char* href, int16_t x, int16_t y, int16_t width, int16_t height, bool note = false) {
    if (!href || width <= 0 || height <= 0 || links.size() >= MAX_LINKS_PER_PAGE) {
      return false;
    }
    const size_t hrefLen = strnlen(href, sizeof(PageLink::href));
    if (hrefLen == 0 || hrefLen == sizeof(PageLink::href)) {
      return false;
    }
    links.emplace_back();
    auto& link = links.back();
    memcpy(link.href, href, hrefLen + 1);
    link.x = x;
    link.y = y;
    link.width = width;
    link.height = height;
    link.note = note;
    return true;
  }

  void render(GfxRenderer& renderer, int fontId, int xOffset, int yOffset, bool skipRuby = false) const;
  // Draws a thin line under each line of body text, across the width of its block. skipRuby as for render().
  void renderGuidelines(const GfxRenderer& renderer, int fontId, int xOffset, int yOffset, int bodyWidth,
                        bool skipRuby = false) const;
  void renderImages(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) const;
  bool serialize(HalFile& sectionFile) const;
  // lowMemory is set when the page is null for lack of memory, so what the file holds may be fine.
  static std::unique_ptr<Page> deserialize(HalFile& file, bool* lowMemory = nullptr);

  // Check if page contains any images (used to force full refresh)
  bool hasImages() const {
    return std::any_of(elements.begin(), elements.end(),
                       [](const std::unique_ptr<PageElement>& el) { return el->getTag() == TAG_PageImage; });
  }
};
