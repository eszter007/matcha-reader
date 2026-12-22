// The cover and thumbnail BMPs of an XTC book, written to and read back from real files.
#include <FsHelpers.h>
#include <HalStorage.h>
#include <Xtc.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include "test/ScopedTempDir.h"

namespace {
size_t largestAllocation = SIZE_MAX;  // a larger array request fails, as on a full heap
}

void* operator new[](const size_t size, const std::nothrow_t&) noexcept {
  return size > largestAllocation ? nullptr : std::malloc(size);
}
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete[](void* p, size_t) noexcept { std::free(p); }

namespace {
using namespace xtc;

// A book of one page: `dark` tells which pixels are black, the others are white.
template <typename Dark>
std::vector<uint8_t> book(const uint16_t width, const uint16_t height, const bool twoBit, const Dark dark) {
  std::vector<uint8_t> pixels;
  if (twoBit) {
    const size_t columnBytes = (height + 7) / 8;
    pixels.assign(width * columnBytes * 2, 0);
    for (int x = 0; x < width; x++) {
      for (int y = 0; y < height; y++) {
        if (!dark(x, y)) continue;
        const size_t at = (width - 1 - x) * columnBytes + y / 8;
        pixels[at] |= 0x80 >> (y % 8);
        pixels[width * columnBytes + at] |= 0x80 >> (y % 8);
      }
    }
  } else {
    const size_t rowBytes = (width + 7) / 8;
    pixels.assign(rowBytes * height, 0xFF);
    for (int x = 0; x < width; x++) {
      for (int y = 0; y < height; y++) {
        if (dark(x, y)) pixels[y * rowBytes + x / 8] &= ~(0x80 >> (x % 8));
      }
    }
  }
  XtcHeader header{};
  header.magic = twoBit ? XTCH_MAGIC : XTC_MAGIC;
  header.versionMajor = 1;
  header.pageCount = 1;
  header.pageTableOffset = sizeof(XtcHeader);
  header.dataOffset = sizeof(XtcHeader) + sizeof(PageTableEntry);
  XtgPageHeader page{};
  page.magic = twoBit ? XTH_MAGIC : XTG_MAGIC;
  page.width = width;
  page.height = height;
  page.dataSize = static_cast<uint32_t>(pixels.size());
  const PageTableEntry entry{header.dataOffset, static_cast<uint32_t>(sizeof(page) + pixels.size()), width, height};

  std::vector<uint8_t> bytes;
  const auto add = [&](const void* data, const size_t size) {
    const auto* p = static_cast<const uint8_t*>(data);
    bytes.insert(bytes.end(), p, p + size);
  };
  add(&header, sizeof(header));
  add(&entry, sizeof(entry));
  add(&page, sizeof(page));
  add(pixels.data(), pixels.size());
  return bytes;
}

class XtcCover : public testing::Test {
 protected:
  void open(const std::vector<uint8_t>& bytes) {
    const std::string path = (dir.path() / "book.xtc").string();
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    xtc = std::make_unique<Xtc>(path, (dir.path() / "cache").string());
    ASSERT_TRUE(xtc->load());
  }
  void TearDown() override {
    largestAllocation = SIZE_MAX;
    HalFileTest::reset();
  }

  static std::vector<uint8_t> read(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
  }

  ScopedTempDir dir;
  std::unique_ptr<Xtc> xtc;
};

int pollsUntilCancel = 0;
bool cancelLater(void*) { return pollsUntilCancel-- <= 0; }

const auto leftHalf = [](const int x, int) { return x < 48; };
}  // namespace

TEST_F(XtcCover, AFailedWriteLeavesNoCover) {
  for (const bool twoBit : {false, true}) {
    open(book(96, 144, twoBit, leftHalf));
    HalFileTest::failNextWrite = true;
    EXPECT_FALSE(xtc->generateCoverBmp()) << twoBit;
    EXPECT_FALSE(Storage.exists(xtc->getCoverBmpPath().c_str())) << twoBit;
    EXPECT_TRUE(xtc->generateCoverBmp()) << twoBit;
    ASSERT_TRUE(Storage.remove(xtc->getCoverBmpPath()));
  }
}

TEST_F(XtcCover, ACutFileIsWrittenAgain) {
  open(book(96, 144, true, leftHalf));
  ASSERT_TRUE(xtc->generateCoverBmp());
  ASSERT_TRUE(xtc->generateThumbBmp(72));
  for (const std::string& path : {xtc->getCoverBmpPath(), xtc->getThumbBmpPath(72)}) {
    const auto whole = read(path);
    std::filesystem::resize_file(path, whole.size() / 2);
    ASSERT_TRUE(path == xtc->getCoverBmpPath() ? xtc->generateCoverBmp() : xtc->generateThumbBmp(72));
    EXPECT_EQ(read(path), whole) << path;
  }
}

// With too little memory for the page, the thumbnail is made from one column at a time. At a height that is not a
// multiple of 8 each column ends with unused bits.
TEST_F(XtcCover, AThumbnailMadeColumnByColumnHasAllColumns) {
  for (const uint16_t height : {144, 145, 151}) {
    open(book(96, height, true, [](int, int) { return true; }));
    largestAllocation = 2000;  // the page has at least 3456 bytes, the thumbnail 576
    ASSERT_TRUE(xtc->generateThumbBmp(72)) << height;
    largestAllocation = SIZE_MAX;
    const auto bmp = read(xtc->getThumbBmpPath(72));
    ASSERT_EQ(bmp.size(), 62u + 72 * 8) << height;  // 48 pixels a row
    int white = 0;
    for (int y = 0; y < 72; y++) {
      for (int x = 0; x < 48; x++) white += (bmp[62 + y * 8 + x / 8] >> (7 - x % 8)) & 1;
    }
    EXPECT_EQ(white, 0) << height;
    ASSERT_TRUE(Storage.remove(xtc->getThumbBmpPath(72)));
  }
}

TEST_F(XtcCover, ACardFailureOrACancelLeavesNoCoverOrThumbnail) {
  struct Case {
    int height;      // of the thumbnail, 0 for the cover
    size_t largest;  // allocation
  };
  // The cover, a scaled thumbnail, one made column by column and a copy of the cover.
  for (const Case& c : {Case{0, SIZE_MAX}, Case{72, SIZE_MAX}, Case{72, 2000}, Case{200, SIZE_MAX}}) {
    SCOPED_TRACE(testing::Message() << c.height << " " << c.largest);
    open(book(96, 144, true, leftHalf));
    if (c.height == 200) ASSERT_TRUE(xtc->generateCoverBmp());
    const std::string path = c.height ? xtc->getThumbBmpPath(c.height) : xtc->getCoverBmpPath();
    const auto make = [&](const Xtc::CancelFn cancel = nullptr) {
      largestAllocation = c.largest;
      const bool made = c.height ? xtc->generateThumbBmp(c.height, cancel) : xtc->generateCoverBmp();
      largestAllocation = SIZE_MAX;
      return made;
    };
    for (bool* failure : {&HalFileTest::failNextWriteOpen, &HalFileTest::failNextWrite, &HalFileTest::failNextClose}) {
      HalFileTest::reset();
      HalFileTest::onlyFor = path.substr(path.rfind('/'));
      *failure = true;
      EXPECT_FALSE(make());
      EXPECT_FALSE(*failure) << "the failure was not reached";
      EXPECT_FALSE(Storage.exists(path.c_str()));
      EXPECT_EQ(HalFileTest::closesWithoutOpen, 0);
    }
    HalFileTest::reset();
    if (c.height) {
      int polls = 0;
      for (pollsUntilCancel = 0; !make(cancelLater); pollsUntilCancel = ++polls) {
        EXPECT_FALSE(Storage.exists(path.c_str())) << polls;
      }
      EXPECT_GT(polls, 1);
    } else {
      EXPECT_TRUE(make());
    }
    EXPECT_TRUE(FsHelpers::hasCompleteBmp("TEST", path));
    std::filesystem::remove_all(dir.path() / "cache");
  }
}
