// What the layout links against but does not need here: drawing an image and decoding one.
#include <Epub/blocks/ImageBlock.h>
#include <Epub/converters/ImageDecoderFactory.h>

#include <cstdio>

ImageBlock::ImageBlock(std::string imagePath, std::string srcPath, int16_t width, int16_t height)
    : imagePath(std::move(imagePath)), srcPath(std::move(srcPath)), width(width), height(height) {}
void ImageBlock::render(GfxRenderer&, int, int) {}
void ImageBlock::renderPlaceholder(GfxRenderer&, int, int) const {}
bool ImageBlock::needsDecode() const { return false; }
bool ImageBlock::serialize(HalFile&) { return false; }
std::unique_ptr<ImageBlock> ImageBlock::deserialize(HalFile&, bool*) { return nullptr; }

namespace {
// Reads the size a "-late" image of the Epub stub carries as text.
class SizeTextDecoder final : public ImageToFramebufferDecoder {
 public:
  bool getDimensions(const std::string& path, ImageDimensions& out) const override {
    HalFile file;
    if (!file.open(path.c_str(), "rb")) return false;
    char text[32] = {};
    file.read(text, sizeof(text) - 1);
    int width = 0;
    int height = 0;
    if (std::sscanf(text, "%dx%d", &width, &height) != 2 || width == 0) return false;
    out = {static_cast<int16_t>(width), static_cast<int16_t>(height)};
    return true;
  }
  bool decodeToFramebuffer(const std::string&, GfxRenderer&, const RenderConfig&) override { return false; }
  const char* getFormatName() const override { return "size text"; }
};
}  // namespace

bool ImageDecoderFactory::isFormatSupported(const std::string& path) { return !path.ends_with(".svg"); }
ImageToFramebufferDecoder* ImageDecoderFactory::getDecoder(const std::string& path) {
  static SizeTextDecoder decoder;
  return path.ends_with(".webp") ? nullptr : &decoder;
}
