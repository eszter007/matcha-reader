#pragma once

#include <memory>
#include <vector>

#include "FakeReader.h"
#include "blocks/ImageBlock.h"

class GfxRenderer;

enum PageElementTag { TAG_PageLine, TAG_PageImage };
struct PageElement {
  virtual ~PageElement() = default;
  virtual PageElementTag getTag() const = 0;
};
struct PageImage final : PageElement {
  explicit PageImage(const std::string& path) : block(path, "", 1, 1) {}
  PageElementTag getTag() const override { return TAG_PageImage; }
  const ImageBlock& getImageBlock() const { return block; }
  ImageBlock block;
};

class Page {
 public:
  Page(const int spine, const int index) : index(index) {
    elements.push_back(std::make_unique<PageImage>(pictureName(spine, index)));
  }
  std::vector<std::unique_ptr<PageElement>> elements;
  void render(GfxRenderer&, int, int, int, bool) const { fake.scanned.push_back(index); }

 private:
  int index;
};
