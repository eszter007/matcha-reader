// Covers and thumbnails of EPUB, text and manga books when the card or the conversion fails. The XTC ones are in
// test/xtc_parser.
#include <Bitmap.h>
#include <BitmapHelpers.h>
#include <CoverBmpFile.h>
#include <Epub.h>
#include <Epub/ContentCache.h>
#include <FsHelpers.h>
#include <GifToBmpConverter.h>
#include <HalStorage.h>
#include <JpegToBmpConverter.h>
#include <MangaPanel.h>
#include <PngToBmpConverter.h>
#include <Txt.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "test/ScopedTempDir.h"

std::unique_ptr<freeink::content::ContentDecryptor> freeink::content::openProtectedBook(const std::string&,
                                                                                        std::string&) {
  return nullptr;
}

// test/content_cache covers these.
namespace content_cache {
void checkSource(const std::string&, const std::string&) {}
void stamp(const std::string&, const std::string&) {}
bool clear(const std::string&) { return true; }
}  // namespace content_cache

namespace {
constexpr int HEIGHT = 60;

// Stands in for a converter: reads the whole image, then writes a BMP of the asked size.
bool convertImage(HalFile& image, Print& out, const int width, const int height,
                  const BmpConvertCancelFn shouldCancel = nullptr, void* cancelCtx = nullptr) {
  uint8_t row[64] = {};
  size_t total = 0;
  for (int n; (n = image.read(row, sizeof(row))) > 0;) total += n;
  BmpHeader header;
  createBmpHeader(&header, width, height, BmpRowOrder::TopDown);
  if (total == 0 || out.write(reinterpret_cast<const uint8_t*>(&header), sizeof(header)) != sizeof(header)) {
    return false;
  }
  const size_t rowBytes = (width + 31) / 32 * 4;
  for (int y = 0; y < height; y++) {
    if (shouldCancel && shouldCancel(cancelCtx)) return false;
    if (out.write(row, rowBytes) != rowBytes) return false;
  }
  return true;
}
}  // namespace

bool JpegToBmpConverter::jpegFileToBmpStream(HalFile& image, Print& out, bool, bool) {
  return convertImage(image, out, 100, 150);
}
bool JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(HalFile& image, Print& out, int width, int height,
                                                         BmpConvertCancelFn shouldCancel, void* cancelCtx, bool*) {
  return convertImage(image, out, width, height, shouldCancel, cancelCtx);
}
bool PngToBmpConverter::pngFileToBmpStream(HalFile& image, Print& out, bool, bool) {
  return convertImage(image, out, 100, 150);
}
bool PngToBmpConverter::pngFileTo1BitBmpStreamWithSize(HalFile& image, Print& out, int width, int height,
                                                       BmpConvertCancelFn shouldCancel, void* cancelCtx) {
  return convertImage(image, out, width, height, shouldCancel, cancelCtx);
}
bool GifToBmpConverter::gifFileToBmpStream(HalFile& image, Print& out, bool, bool) {
  return convertImage(image, out, 100, 150);
}
bool GifToBmpConverter::gifFileTo1BitBmpStreamWithSize(HalFile& image, Print& out, int width, int height) {
  return convertImage(image, out, width, height);
}

namespace {
void add(std::string& to, const uint32_t value, const int bytes) {
  for (int i = 0; i < bytes; i++) to += static_cast<char>(value >> (8 * i));
}

// 120x180 pixels, 24 bits, left half black.
std::string bmpImage() {
  constexpr int WIDTH = 120, ROWS = 180, ROW_BYTES = WIDTH * 3;
  std::string bmp = "BM";
  for (const uint32_t value :
       {54 + ROW_BYTES * ROWS, 0, 54, 40, WIDTH, -ROWS, 1 | 24 << 16, 0, ROW_BYTES * ROWS, 0, 0, 0, 0}) {
    add(bmp, value, 4);
  }
  for (int y = 0; y < ROWS; y++) bmp += std::string(ROW_BYTES / 2, '\0') + std::string(ROW_BYTES / 2, '\xFF');
  return bmp;
}

struct Entry {
  std::string name, data;
};

// An archive of stored entries.
std::string zip(const std::vector<Entry>& entries) {
  std::string bytes, directory;
  for (const auto& [name, data] : entries) {
    std::string info;  // the fields that both headers have
    add(info, 20, 2);  // version
    add(info, 0, 12);  // flags, method, time, date and CRC
    add(info, data.size(), 4);
    add(info, data.size(), 4);
    add(info, name.size(), 2);
    add(info, 0, 2);  // extra field
    directory += "PK\1\2";
    add(directory, 20, 2);
    directory += info;
    add(directory, 0, 10);  // comment, disk and attributes
    add(directory, bytes.size(), 4);
    directory += name;
    bytes += "PK\3\4" + info + name + data;
  }
  std::string end = "PK\5\6";
  add(end, 0, 4);  // disks
  add(end, entries.size(), 2);
  add(end, entries.size(), 2);
  add(end, directory.size(), 4);
  add(end, bytes.size(), 4);
  add(end, 0, 2);  // comment
  return bytes + directory + end;
}

int pollsUntilCancel = 0;
bool cancelLater(void*) { return pollsUntilCancel-- <= 0; }

class CoverFiles : public testing::Test {
 protected:
  void SetUp() override { testRoot() = dir.path().string(); }
  void TearDown() override {
    HalFileTest::reset();
    testRoot().clear();
  }

  void write(const std::string& path, const std::string& bytes) {
    std::filesystem::create_directories(std::filesystem::path(testRootPath(path.c_str())).parent_path());
    std::ofstream(testRootPath(path.c_str()), std::ios::binary) << bytes;
  }
  std::string read(const std::string& path) {
    std::ifstream in(testRootPath(path.c_str()), std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
  }
  std::vector<std::string> files(const std::string& folder) {
    std::vector<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator(testRootPath(folder.c_str()))) {
      names.push_back(entry.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    return names;
  }

  // Runs `make` with each failure on the file `path`: it must report the failure and leave no file. Then without
  // one: it must write a whole BMP.
  template <typename Make>
  void failsCleanly(const std::string& path, const Make make) {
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
    EXPECT_TRUE(make());
    EXPECT_TRUE(FsHelpers::hasCompleteBmp("TEST", path));
  }

  ScopedTempDir dir;
};

class EpubCoverFiles : public CoverFiles, public testing::WithParamInterface<const char*> {
 protected:
  void SetUp() override {
    CoverFiles::SetUp();
    const std::string cover = std::string("cover.") + GetParam();
    write("/book.epub",
          zip({{"META-INF/container.xml", R"(<container><rootfiles><rootfile full-path="content.opf")"
                                          R"( media-type="application/oebps-package+xml"/></rootfiles></container>)"},
               {"content.opf", R"(<package><metadata><meta name="cover" content="c"/></metadata><manifest>)"
                               R"(<item id="c" href=")" +
                                   cover + R"(" media-type="image/)" + GetParam() +
                                   R"("/><item id="t" href="a.xhtml" media-type="application/xhtml+xml"/></manifest>)"
                                   R"(<spine><itemref idref="t"/></spine></package>)"},
               {"a.xhtml", "<html><body>Text</body></html>"},
               {cover, bmpImage()}}));
    Storage.mkdir("/cache");
    epub = std::make_unique<Epub>("/book.epub", "/cache");
    ASSERT_TRUE(epub->load(true, true));
    ASSERT_TRUE(epub->hasCoverImage());
    before = files(epub->getCachePath());
  }
  // The files in the cache folder that loading the book did not make.
  std::vector<std::string> made() {
    std::vector<std::string> names;
    const auto now = files(epub->getCachePath());
    std::set_difference(now.begin(), now.end(), before.begin(), before.end(), std::back_inserter(names));
    return names;
  }
  using Names = std::vector<std::string>;

  std::unique_ptr<Epub> epub;
  Names before;
};
}  // namespace

TEST_P(EpubCoverFiles, ACardFailureLeavesNoThumbnail) {
  failsCleanly(epub->getThumbBmpPath(HEIGHT), [&] { return epub->generateThumbBmp(HEIGHT); });
  EXPECT_EQ(made(), Names{"thumb_60.bmp"});
}

TEST_P(EpubCoverFiles, ACardFailureLeavesNoCover) {
  const std::string path = epub->getCoverBmpPath();
  failsCleanly(path, [&] { return epub->generateCoverBmp(); });
  EXPECT_EQ(made(), Names{path.substr(path.rfind('/') + 1)});
}

TEST_P(EpubCoverFiles, ACutThumbnailIsWrittenAgain) {
  ASSERT_TRUE(epub->generateThumbBmp(HEIGHT));
  const std::string whole = read(epub->getThumbBmpPath(HEIGHT));
  write(epub->getThumbBmpPath(HEIGHT), whole.substr(0, whole.size() / 2));
  EXPECT_TRUE(epub->generateThumbBmp(HEIGHT));
  EXPECT_EQ(read(epub->getThumbBmpPath(HEIGHT)), whole);
}

TEST_P(EpubCoverFiles, AnUnpackedCoverWithAFailureIsNotKept) {
  const bool bmp = std::string(GetParam()) == "bmp";
  for (bool* failure : {&HalFileTest::failNextWriteOpen, &HalFileTest::failNextWrite, &HalFileTest::failNextClose}) {
    HalFileTest::reset();
    HalFileTest::onlyFor = bmp ? ".cover-source.bmp.part" : std::string(".cover.") + GetParam();
    *failure = true;
    EXPECT_FALSE(epub->generateThumbBmp(HEIGHT));
    EXPECT_FALSE(*failure);
    EXPECT_EQ(HalFileTest::closesWithoutOpen, 0);
    EXPECT_FALSE(Storage.exists((epub->getCachePath() + "/.cover-source.bmp").c_str()));
    EXPECT_FALSE(Storage.exists(epub->getThumbBmpPath(HEIGHT).c_str()));
    EXPECT_TRUE(epub->hasCoverImage());
  }
  HalFileTest::reset();
  EXPECT_TRUE(epub->generateThumbBmp(HEIGHT));
  EXPECT_EQ(made(), Names{"thumb_60.bmp"});
}

TEST_P(EpubCoverFiles, ACancelLeavesNoThumbnail) {
  const std::string type = GetParam();
  if (type == "gif") {  // converted to its end
    pollsUntilCancel = 0;
    EXPECT_TRUE(epub->generateThumbBmp(HEIGHT, cancelLater));
    return;
  }
  int cancelled = 0;
  bool unpackedKept = false;
  for (int polls = 0;; polls++) {
    pollsUntilCancel = polls;
    if (epub->generateThumbBmp(HEIGHT, cancelLater)) break;
    cancelled++;
    for (const std::string& name : made()) {
      EXPECT_EQ(name, ".cover-source.bmp") << polls;
      unpackedKept = true;
    }
    EXPECT_FALSE(epub->coverUnsupported());
  }
  EXPECT_GT(cancelled, HEIGHT / 2);
  EXPECT_EQ(unpackedKept, type == "bmp");
  EXPECT_EQ(made(), Names{"thumb_60.bmp"});
}

INSTANTIATE_TEST_SUITE_P(Types, EpubCoverFiles, testing::Values("bmp", "jpg", "png", "gif"),
                         [](const auto& type) { return std::string(type.param); });

// The unpacked BMP cover is the slow part, so the next try does not unpack it again.
TEST_F(CoverFiles, ACancelledBmpThumbnailGoesOnFromTheUnpackedCover) {
  write("/book.epub",
        zip({{"META-INF/container.xml", R"(<container><rootfiles><rootfile full-path="content.opf")"
                                        R"( media-type="application/oebps-package+xml"/></rootfiles></container>)"},
             {"content.opf", R"(<package><metadata><meta name="cover" content="c"/></metadata><manifest>)"
                             R"(<item id="c" href="c.bmp" media-type="image/bmp"/></manifest><spine/></package>)"},
             {"c.bmp", bmpImage()}}));
  Storage.mkdir("/cache");
  Epub epub("/book.epub", "/cache");
  ASSERT_TRUE(epub.load(true, true));
  const std::string unpacked = epub.getCachePath() + "/.cover-source.bmp";
  for (int polls = 0; !Storage.exists(unpacked.c_str()); polls++) {
    pollsUntilCancel = polls;
    ASSERT_FALSE(epub.generateThumbBmp(HEIGHT, cancelLater));
  }
  HalFileTest::onlyFor = ".part";
  HalFileTest::failNextWriteOpen = true;
  EXPECT_TRUE(epub.generateThumbBmp(HEIGHT));
  EXPECT_TRUE(HalFileTest::failNextWriteOpen);  // nothing was unpacked
  EXPECT_FALSE(Storage.exists(unpacked.c_str()));
}

TEST_F(CoverFiles, ACardFailureLeavesNoCoverOfATextBook) {
  for (const std::string type : {"bmp", "jpg", "png"}) {
    SCOPED_TRACE(type);
    write("/cover." + type, bmpImage());
    for (const int height : {0, HEIGHT}) {
      const std::string path = "/out_" + std::to_string(height) + type + ".bmp";
      failsCleanly(path, [&] { return Txt::convertCoverImageToBmp("/cover." + type, path, height); });
      if (type == "bmp") EXPECT_EQ(read(path), bmpImage());
    }
  }
  HalFileTest::readsUntilFailure = 3;
  EXPECT_FALSE(Txt::convertCoverImageToBmp("/cover.bmp", "/cut.bmp"));
  EXPECT_FALSE(Storage.exists("/cut.bmp"));
}

TEST_F(CoverFiles, ACardFailureOrACancelLeavesNoMangaThumbnail) {
  for (const std::string type : {"bmp", "jpg", "png"}) {
    SCOPED_TRACE(type);
    write("/" + type + "/page_0000." + type, bmpImage());
    const manga::MangaBook book("/" + type);
    const std::string path = book.getThumbBmpPath(HEIGHT);
    int polls = 0;
    pollsUntilCancel = polls;
    while (!book.generateThumbBmp(HEIGHT, cancelLater)) {
      EXPECT_FALSE(Storage.exists(path.c_str())) << polls;
      pollsUntilCancel = ++polls;
    }
    EXPECT_GT(polls, HEIGHT / 2);
    ASSERT_TRUE(Storage.remove(path));
    failsCleanly(path, [&] { return book.generateThumbBmp(HEIGHT); });
  }
}

TEST_F(CoverFiles, AFileThatIsNotFinishedIsRemoved) {
  {
    CoverBmpFile file;
    ASSERT_TRUE(file.open("TEST", "/cover.bmp"));
    ASSERT_TRUE(file.put("BM", 2));
  }
  EXPECT_FALSE(Storage.exists("/cover.bmp"));
  CoverBmpFile neverOpened;
  EXPECT_FALSE(neverOpened.finish(true));
  EXPECT_EQ(HalFileTest::closesWithoutOpen, 0);
}
