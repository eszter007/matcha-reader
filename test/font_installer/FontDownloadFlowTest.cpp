// A TTF file through the same calls FontDownloadActivity::downloadFamily() makes: stage with
// HttpDownloader, hash while it arrives, then install with FontInstaller.
#include <FontInstaller.h>
#include <HalStorage.h>
#include <ResumableFetch.h>
#include <gtest/gtest.h>
#include <mbedtls/sha256.h>
#include <network/HttpDownloader.h>

#include <string>

namespace {

constexpr char FONT[] = "/.fonts/Literata-TTF/Literata.ttf";
constexpr char STAGED[] = "/.fonts/Literata-TTF/Literata.ttf.part";
// Where HttpDownloader stages its own copy of STAGED.
constexpr char IN_TRANSFER[] = "/.fonts/Literata-TTF/Literata.ttf.part.part";

std::string ttfBytes(const char fill) { return std::string("\0\1\0\0", 4) + std::string(9000, fill); }

struct Digest {
  uint8_t bytes[32] = {};
};

Digest digestOf(const std::string& data) {
  Digest out;
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);
  mbedtls_sha256_update(&sha, reinterpret_cast<const unsigned char*>(data.data()), data.size());
  mbedtls_sha256_finish(&sha, out.bytes);
  return out;
}

std::string contentOf(const char* path) {
  const auto found = fake::files.find(path);
  return found == fake::files.end() ? "" : std::string(found->second->bytes.begin(), found->second->bytes.end());
}

class FontDownloadFlowTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fakefetch::reset();
    fake::add(FONT, oldFont);
    fakefetch::body = newFont;
  }
  void TearDown() override {
    fake::reset();
    fakefetch::reset();
  }

  // One file of downloadFamily(): Back is pressed once `cancelAt` bytes have arrived (0: never).
  FontInstaller::Error download(const size_t cancelAt, HttpDownloader::DownloadError& result) {
    FontInstaller::removeStagedFile(FONT);
    FontInstaller::DownloadDigest digest;
    const HttpDownloader::BodyObserver observer = digest.observer();
    bool cancel = false;
    result = HttpDownloader::downloadToFile(
        "https://example.com/Literata.ttf", STAGED,
        [&](const size_t downloaded, size_t) {
          if (cancelAt > 0 && downloaded >= cancelAt) cancel = true;
        },
        &cancel, "", "", {}, false, nullptr, SIZE_MAX, nullptr, &observer);
    if (result != HttpDownloader::OK) return FontInstaller::Error::OK;
    uint8_t actual[32] = {};
    digest.finish(actual);
    return FontInstaller::installStagedHashedFile(FONT, static_cast<uint32_t>(newFont.size()), digestOf(newFont).bytes,
                                                  actual, true);
  }

  const std::string oldFont = ttfBytes('o');
  const std::string newFont = ttfBytes('n');
};

TEST_F(FontDownloadFlowTest, CancelInTheMiddleLeavesNoPartialFileAndKeepsTheOldFont) {
  HttpDownloader::DownloadError result{};
  download(/*cancelAt=*/4000, result);
  EXPECT_EQ(result, HttpDownloader::ABORTED);
  EXPECT_EQ(contentOf(FONT), oldFont);
  EXPECT_FALSE(Storage.exists(STAGED));
  EXPECT_FALSE(Storage.exists(IN_TRANSFER));
  EXPECT_EQ(fake::notedWrites, 0u);

  // The next attempt starts from byte 0 and installs the whole file.
  EXPECT_EQ(download(0, result), FontInstaller::Error::OK);
  EXPECT_EQ(result, HttpDownloader::OK);
  EXPECT_EQ(contentOf(FONT), newFont);
  EXPECT_EQ(fake::notedWrites, newFont.size());  // for the free-space check
  EXPECT_FALSE(Storage.exists(STAGED));
  EXPECT_FALSE(Storage.exists(IN_TRANSFER));
}

TEST_F(FontDownloadFlowTest, ALeftoverFromAPowerLossIsReplaced) {
  fake::add(STAGED, newFont.substr(0, 3000));
  fake::add(IN_TRANSFER, newFont.substr(0, 2000));
  HttpDownloader::DownloadError result{};
  EXPECT_EQ(download(0, result), FontInstaller::Error::OK);
  EXPECT_EQ(contentOf(FONT), newFont);
  EXPECT_FALSE(Storage.exists(STAGED));
  EXPECT_FALSE(Storage.exists(IN_TRANSFER));
}

TEST_F(FontDownloadFlowTest, AServerThatStartsOverGivesTheRightHash) {
  fakefetch::restartAfter = 5000;
  HttpDownloader::DownloadError result{};
  EXPECT_EQ(download(0, result), FontInstaller::Error::OK);
  EXPECT_EQ(result, HttpDownloader::OK);
  EXPECT_EQ(contentOf(FONT), newFont);
}

TEST_F(FontDownloadFlowTest, AFullCardKeepsTheOldFont) {
  fake::failWrite = 3;  // the card fills during the fourth chunk
  HttpDownloader::DownloadError result{};
  download(0, result);
  EXPECT_EQ(result, HttpDownloader::FILE_ERROR);
  EXPECT_EQ(contentOf(FONT), oldFont);
  EXPECT_FALSE(Storage.exists(STAGED));
  EXPECT_FALSE(Storage.exists(IN_TRANSFER));
}

TEST_F(FontDownloadFlowTest, ADownloadOverAFileKeepsTheUsersBackup) {
  constexpr char BOOK[] = "/Books/a.epub";
  constexpr char BACKUP[] = "/Books/a.epub.bak";
  const auto get = [&] { return HttpDownloader::downloadToFile("https://example.com/a.epub", BOOK, nullptr); };
  fake::add(BOOK, "old");
  fake::add(BACKUP, "mine");

  fake::failRenameFrom = "/Books/a.epub.part";
  EXPECT_EQ(get(), HttpDownloader::FILE_ERROR);
  EXPECT_EQ(contentOf(BOOK), "old");
  EXPECT_EQ(contentOf(BACKUP), "mine");
  fake::failRenameFrom.clear();

  // close() writes the final size: without it the new file is not complete.
  fake::failClosePath = "/Books/a.epub.part";
  EXPECT_EQ(get(), HttpDownloader::FILE_ERROR);
  EXPECT_EQ(contentOf(BOOK), "old");
  EXPECT_EQ(fake::notedWrites, 0u);

  EXPECT_EQ(get(), HttpDownloader::OK);
  EXPECT_EQ(contentOf(BOOK), newFont);
  EXPECT_EQ(contentOf(BACKUP), "mine");
  EXPECT_FALSE(Storage.exists("/Books/a.epub.part"));
}

TEST_F(FontDownloadFlowTest, ADownloadDoesNotReplaceAFolder) {
  fake::add("/Books/a.epub", "old");
  EXPECT_EQ(HttpDownloader::downloadToFile("https://example.com/a", "/Books", nullptr), HttpDownloader::FILE_ERROR);
  EXPECT_EQ(contentOf("/Books/a.epub"), "old");
  EXPECT_FALSE(Storage.exists("/Books.part"));
}

TEST_F(FontDownloadFlowTest, OtherBytesThanTheCatalogNamesAreRefused) {
  fakefetch::body = ttfBytes('x');
  HttpDownloader::DownloadError result{};
  EXPECT_EQ(download(0, result), FontInstaller::Error::CHECKSUM_MISMATCH);
  EXPECT_EQ(contentOf(FONT), oldFont);
  EXPECT_FALSE(Storage.exists(STAGED));
}

}  // namespace
