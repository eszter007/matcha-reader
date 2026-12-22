#include <HalStorage.h>
#include <gtest/gtest.h>

#include <string>

#include "network/FontUpload.h"

namespace {
constexpr const char* FONT = "/.fonts/Bitter/Bitter_14.cpfont";
constexpr const char* PART = "/.fonts/Bitter/Bitter_14.cpfont.part";
constexpr const char* BACKUP = "/.fonts/Bitter/Bitter_14.cpfont.bak";

std::string cpfont(const size_t size) {
  std::string data("CPFONT\0\0", 8);
  while (data.size() < size) data += static_cast<char>('a' + data.size() % 23);
  return data;
}

std::string contents(const char* path) {
  const auto found = fake::files.find(path);
  if (found == fake::files.end()) return "<none>";
  return {found->second->bytes.begin(), found->second->bytes.end()};
}

class FontUploadTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fake::add(FONT, "old");
  }
  void TearDown() override { fake::reset(); }

  bool send(const std::string& data, const size_t chunk) {
    for (size_t at = 0; at < data.size(); at += chunk) {
      const std::string part = data.substr(at, chunk);
      if (!upload.write(reinterpret_cast<const uint8_t*>(part.data()), part.size())) return false;
    }
    return true;
  }
  void expectOldFontOnly() {
    EXPECT_EQ(contents(FONT), "old");
    EXPECT_EQ(fake::files.count(PART), 0u);
    EXPECT_EQ(fake::files.count(BACKUP), 0u);
  }

  FontUpload upload;
};

TEST_F(FontUploadTest, ReplacesTheFontOnlyAtTheEnd) {
  const std::string data = cpfont(10000);
  ASSERT_TRUE(upload.begin(FONT, false));
  ASSERT_TRUE(send(data, 1436));
  EXPECT_EQ(contents(FONT), "old");
  ASSERT_TRUE(upload.finish());
  EXPECT_EQ(contents(FONT), data);
  EXPECT_EQ(fake::files.count(PART), 0u);
  EXPECT_EQ(fake::files.count(BACKUP), 0u);

  // The server reports a client that leaves after the end as an abort: the new font stays.
  upload.abort();
  EXPECT_EQ(contents(FONT), data);
}

TEST_F(FontUploadTest, DroppedConnectionKeepsTheOldFont) {
  ASSERT_TRUE(upload.begin(FONT, false));
  ASSERT_TRUE(send(cpfont(9000), 1436));
  upload.abort();
  expectOldFontOnly();
  EXPECT_FALSE(upload.finish());
}

TEST_F(FontUploadTest, FullCardKeepsTheOldFont) {
  ASSERT_TRUE(upload.begin(FONT, false));
  fake::failWrite = 1;
  EXPECT_FALSE(send(cpfont(10000), 1436));
  EXPECT_STREQ(upload.error(), FontUpload::CARD_ERROR);
  EXPECT_FALSE(upload.finish());
  expectOldFontOnly();

  // The last, partly filled buffer
  ASSERT_TRUE(upload.begin(FONT, false));
  ASSERT_TRUE(send(cpfont(5000), 1436));
  fake::failWrite = 0;
  EXPECT_FALSE(upload.finish());
  EXPECT_STREQ(upload.error(), FontUpload::CARD_ERROR);
  expectOldFontOnly();
}

TEST_F(FontUploadTest, FailedCloseKeepsTheOldFont) {
  ASSERT_TRUE(upload.begin(FONT, false));
  ASSERT_TRUE(send(cpfont(5000), 1436));
  fake::failClosePath = PART;
  EXPECT_FALSE(upload.finish());
  EXPECT_STREQ(upload.error(), FontUpload::CARD_ERROR);
  expectOldFontOnly();
}

TEST_F(FontUploadTest, FailedReplaceKeepsTheOldFont) {
  for (const int failingRename : {0, 1}) {
    ASSERT_TRUE(upload.begin(FONT, false));
    ASSERT_TRUE(send(cpfont(5000), 1436));
    fake::failRename = failingRename;
    EXPECT_FALSE(upload.finish());
    expectOldFontOnly();
  }
}

TEST_F(FontUploadTest, FailedUploadAfterAnInterruptedReplaceRestoresTheOldFont) {
  // The power went between the two renames, or (exFAT) during the second one.
  for (const bool emptyFont : {false, true}) {
    fake::files.erase(FONT);
    if (emptyFont) fake::add(FONT, "");
    fake::add(BACKUP, "old");
    fake::add(PART, "new");
    ASSERT_TRUE(upload.begin(FONT, false));
    upload.abort();
    expectOldFontOnly();
  }
}

TEST_F(FontUploadTest, DoesNotStartWhileTheOldFontCannotBeRestored) {
  fake::files.erase(FONT);
  fake::add(BACKUP, "old");
  fake::add(PART, "new");
  fake::failRename = 0;
  EXPECT_FALSE(upload.begin(FONT, false));
  upload.abort();
  EXPECT_EQ(contents(BACKUP), "old");
  EXPECT_EQ(contents(PART), "new");
}

TEST_F(FontUploadTest, FailedUploadLeavesTheUsersOwnBackupAlone) {
  fake::files.erase(FONT);
  fake::add(BACKUP, "mine");
  ASSERT_TRUE(upload.begin(FONT, false));
  upload.abort();
  EXPECT_EQ(contents(BACKUP), "mine");
  EXPECT_EQ(contents(FONT), "<none>");
}

TEST_F(FontUploadTest, ChecksTheTypeWithAnyChunkSize) {
  for (const size_t chunk : {1, 3, 7, 8, 1436}) {
    ASSERT_TRUE(upload.begin(FONT, false));
    EXPECT_FALSE(send("not a font file", chunk)) << chunk;
    EXPECT_STREQ(upload.error(), "Invalid font file");
    EXPECT_FALSE(upload.finish());
    expectOldFontOnly();
  }
  ASSERT_TRUE(upload.begin(FONT, false));
  EXPECT_TRUE(send(cpfont(20), 3));
  EXPECT_TRUE(upload.finish());
  EXPECT_EQ(contents(FONT), cpfont(20));
}

TEST_F(FontUploadTest, RefusesAFileTooShortForTheTypeCheck) {
  for (const char* data : {"", "abc", "CPFONT"}) {
    ASSERT_TRUE(upload.begin(FONT, false));
    ASSERT_TRUE(send(data, 1436));
    EXPECT_FALSE(upload.finish()) << data;
    EXPECT_STREQ(upload.error(), "Invalid font file");
    expectOldFontOnly();
  }
}

TEST_F(FontUploadTest, VectorFontsHaveTheirOwnTypes) {
  const std::string ttf("\0\1\0\0abcd", 8);
  ASSERT_TRUE(upload.begin("/.fonts/Vec/Vec.ttf", true));
  EXPECT_TRUE(send(ttf, 1436));
  EXPECT_TRUE(upload.finish());
  EXPECT_EQ(contents("/.fonts/Vec/Vec.ttf"), ttf);
  ASSERT_TRUE(upload.begin("/.fonts/Vec/Vec.ttf", true));
  EXPECT_FALSE(send(cpfont(20), 1436));
  EXPECT_EQ(contents("/.fonts/Vec/Vec.ttf"), ttf);
}

TEST_F(FontUploadTest, ABackupOfTheUserStays) {
  // No installed font yet, so nothing to back up.
  fake::files.erase(FONT);
  fake::add(BACKUP, "mine");
  ASSERT_TRUE(upload.begin(FONT, false));
  ASSERT_TRUE(send(cpfont(50), 50));
  fake::failRenameFrom = PART;
  EXPECT_FALSE(upload.finish());
  fake::failRenameFrom.clear();
  EXPECT_EQ(fake::files.count(PART), 0u);
  ASSERT_TRUE(upload.begin(FONT, false));
  ASSERT_TRUE(send(cpfont(50), 50));
  ASSERT_TRUE(upload.finish());
  EXPECT_EQ(contents(FONT), cpfont(50));
  EXPECT_EQ(contents(BACKUP), "mine");

  fake::add(FONT, "old");
  for (const bool fails : {true, false}) {
    fake::add(BACKUP, "mine");
    const std::string data = cpfont(100);
    ASSERT_TRUE(upload.begin(FONT, false));
    ASSERT_TRUE(send(data, 50));
    if (fails) fake::failRenameFrom = PART;
    EXPECT_EQ(upload.finish(), !fails);
    fake::failRenameFrom.clear();
    EXPECT_EQ(contents(FONT), fails ? "old" : data);
    EXPECT_EQ(contents(BACKUP), "mine");
    EXPECT_EQ(fake::files.count(PART), 0u);
  }
}
}  // namespace
