#include <Epub.h>
#include <Epub/Page.h>
#include <Epub/TokenBoundary.h>
#include <Epub/blocks/ImageBlock.h>
#include <Epub/blocks/TextBlock.h>
#include <Epub/converters/ImageDecoderFactory.h>
#include <Epub/converters/ImageToFramebufferDecoder.h>
#include <Epub/hyphenation/Hyphenator.h>
#include <GfxRenderer.h>

const char* lookupHtmlEntity(const char*, size_t) { return nullptr; }

#include <BidiUtils.h>

bool isExplicitHyphen(uint32_t) { return false; }
bool isSoftHyphen(uint32_t cp) { return cp == 0x00AD; }

// Only at a soft hyphen.
std::vector<Hyphenator::BreakInfo> Hyphenator::breakOffsets(const std::string& word, bool) {
  const size_t softHyphen = word.find("\xC2\xAD");
  if (softHyphen == std::string::npos) return {};
  return {{softHyphen + 2, true}};
}

// Per-line word data the drop-cap tests read back; refilled from the real TextBlocks after each
// layout (see DropCapTest::layout). Global scope on purpose -- an extern inside the anonymous
// namespace would name a different symbol.
std::vector<std::vector<std::string>> stubLineWords;
std::vector<std::vector<int16_t>> stubLineXPos;

ImageBlock::ImageBlock(std::string imagePath, std::string srcPath, int16_t width, int16_t height)
    : imagePath(std::move(imagePath)), srcPath(std::move(srcPath)), width(width), height(height) {}

bool ImageDecoderFactory::isFormatSupported(const std::string& path) {
  return Epub::enableGifProbeForTest && path.ends_with(".gif");
}
ImageToFramebufferDecoder* ImageDecoderFactory::getDecoder(const std::string&) { return nullptr; }

void ImageBlock::render(GfxRenderer&, int, int) {}
bool ImageBlock::serialize(serialization::BufferedFileWriter&) { return false; }
std::unique_ptr<ImageBlock> ImageBlock::deserialize(HalFile&, bool*) { return nullptr; }
