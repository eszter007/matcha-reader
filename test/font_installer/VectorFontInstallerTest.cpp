#include <CrossPointSettings.h>
#include <FontInstaller.h>
#include <HalStorage.h>
#include <gtest/gtest.h>
#include <mbedtls/sha256.h>

#include <algorithm>
#include <cstdio>
#include <string>

namespace {

constexpr char FONT[] = "/.fonts/Literata-TTF/Literata.ttf";
constexpr char STAGED[] = "/.fonts/Literata-TTF/Literata.ttf.part";
constexpr char LICENSE[] = "/.fonts/Literata-TTF/OFL.txt";

// TrueType header, then more bytes than one read of the hash loop.
std::string ttfBytes(const char fill) { return std::string("\0\1\0\0", 4) + std::string(5000, fill); }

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

class VectorFontInstallerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fake::add(FONT, oldFont);
  }
  void TearDown() override { fake::reset(); }
  // `expected` is the content the catalog describes; the digest of the staged bytes is what the
  // download computed while they arrived.
  FontInstaller::Error install(const std::string& expected, const uint32_t size, const bool fontFile = true,
                               const char* path = FONT) {
    const std::string staged = contentOf((std::string(path) + ".part").c_str());
    return FontInstaller::installStagedHashedFile(path, size, digestOf(expected).bytes, digestOf(staged).bytes,
                                                  fontFile);
  }
  void expectOldFontKept() {
    EXPECT_EQ(contentOf(FONT), oldFont);
    EXPECT_FALSE(Storage.exists(STAGED));
  }

  const std::string oldFont = ttfBytes('o');
  const std::string newFont = ttfBytes('n');
};

TEST_F(VectorFontInstallerTest, MatchingFileReplacesTheFont) {
  fake::add(STAGED, newFont);
  EXPECT_EQ(install(newFont, newFont.size()), FontInstaller::Error::OK);
  EXPECT_EQ(contentOf(FONT), newFont);
  EXPECT_FALSE(Storage.exists(STAGED));
}

TEST_F(VectorFontInstallerTest, OtherContentOfTheSameSizeIsRefused) {
  fake::add(STAGED, newFont);
  EXPECT_EQ(install(ttfBytes('x'), newFont.size()), FontInstaller::Error::CHECKSUM_MISMATCH);
  expectOldFontKept();
}

TEST_F(VectorFontInstallerTest, ShortFileIsRefused) {
  // The server closed early: the bytes that arrived match their own hash, but not the size.
  const std::string cut = newFont.substr(0, 1000);
  fake::add(STAGED, cut);
  EXPECT_EQ(install(cut, newFont.size()), FontInstaller::Error::CHECKSUM_MISMATCH);
  expectOldFontKept();
}

TEST_F(VectorFontInstallerTest, ErrorPageIsNoFont) {
  const std::string page = "<html>404: Not Found</html>";
  fake::add(STAGED, page);
  EXPECT_EQ(install(page, page.size()), FontInstaller::Error::INVALID_FILE);
  expectOldFontKept();
}

TEST_F(VectorFontInstallerTest, OpenTypeAndCollectionHeadersAreFonts) {
  for (const char* tag : {"OTTO", "ttcf", "true"}) {
    const std::string font = std::string(tag) + std::string(100, 'f');
    fake::add(STAGED, font);
    EXPECT_EQ(install(font, font.size()), FontInstaller::Error::OK) << tag;
    EXPECT_EQ(contentOf(FONT), font) << tag;
  }
}

TEST_F(VectorFontInstallerTest, LicenseTextNeedsNoFontHeader) {
  const std::string license = "Copyright 2017 The Literata Project Authors\nSIL OPEN FONT LICENSE Version 1.1\n";
  fake::add(std::string(LICENSE) + ".part", license);
  EXPECT_EQ(install(license, license.size(), /*fontFile=*/false, LICENSE), FontInstaller::Error::OK);
  EXPECT_EQ(contentOf(LICENSE), license);
}

TEST(DownloadDigestTest, ChunksAndARestartGiveTheDigestOfTheFinalBytes) {
  const std::string font = ttfBytes('d');
  FontInstaller::DownloadDigest digest;
  const auto* bytes = reinterpret_cast<const uint8_t*>(font.data());
  digest.update(bytes, 700);  // the server then ignores Range and starts over
  digest.restart();
  for (size_t at = 0; at < font.size(); at += 1000) digest.update(bytes + at, std::min<size_t>(1000, font.size() - at));
  uint8_t out[32] = {};
  digest.finish(out);
  EXPECT_EQ(std::string(reinterpret_cast<char*>(out), 32),
            std::string(reinterpret_cast<char*>(digestOf(font).bytes), 32));
}

TEST(LooseFontDeleteTest, RemovesOnlyThatFileAndForgetsItInTheSettings) {
  fake::reset();
  const char inspectable[12] = {'\x01', '\x90', '\0'};  // weight 400, as the FtFont stub reads it
  fake::add("/fonts/Bookerly.ttf", std::string(inspectable, sizeof(inspectable)));
  fake::add("/fonts/Other.ttf", std::string(inspectable, sizeof(inspectable)));
  fake::add("/.fonts/Bookerly.otf", std::string(inspectable, sizeof(inspectable)));  // the same row
  std::snprintf(SETTINGS.sdFontFamilyName, sizeof(SETTINGS.sdFontFamilyName), "%s", "bookerly");
  SdCardFontRegistry registry;
  ASSERT_TRUE(registry.discover());
  ASSERT_NE(registry.findFamily("Bookerly"), nullptr);
  const FontInstaller installer{registry};
  const uint32_t deletionsBefore = FontInstaller::deletionCount();

  EXPECT_EQ(installer.deleteLooseFont("Bookerly"), FontInstaller::Error::OK);
  EXPECT_FALSE(Storage.exists("/fonts/Bookerly.ttf"));
  EXPECT_FALSE(Storage.exists("/.fonts/Bookerly.otf"));
  EXPECT_TRUE(Storage.exists("/fonts/Other.ttf"));
  EXPECT_TRUE(Storage.exists("/fonts"));
  EXPECT_STREQ(SETTINGS.sdFontFamilyName, "");
  EXPECT_EQ(FontInstaller::deletionCount(), deletionsBefore + 1);
  EXPECT_EQ(FontInstaller::familyOnCard("Other"), FontInstaller::OnCard::Present);
  EXPECT_EQ(FontInstaller::familyOnCard("Bookerly"), FontInstaller::OnCard::Missing);
  // Only a loose family goes this way.
  EXPECT_EQ(installer.deleteLooseFont("Missing"), FontInstaller::Error::INVALID_FAMILY_NAME);
}

TEST_F(VectorFontInstallerTest, FailedMoveKeepsTheOldFont) {
  fake::add(STAGED, newFont);
  fake::failRename = 1;
  EXPECT_EQ(install(newFont, newFont.size()), FontInstaller::Error::SD_WRITE_ERROR);
  EXPECT_TRUE(fake::failureTriggered);
  expectOldFontKept();
}

}  // namespace
