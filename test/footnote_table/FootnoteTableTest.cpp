#include <FootnoteTableIo.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <gtest/gtest.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {
constexpr const char* SECTION = "/.crosspoint/epub_1/sections/3.bin";

template <typename T>
void put(std::string& out, const T& value) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(value));
}

// A section file of page data, then the link table and its offset.
void writeSection(const std::vector<std::pair<uint16_t, std::string>>& links) {
  std::string bytes(40, 'p');
  const auto tableOffset = static_cast<uint32_t>(bytes.size());
  put(bytes, static_cast<uint16_t>(links.size()));
  for (const auto& [page, href] : links) {
    put(bytes, page);
    char number[FOOTNOTE_NUMBER_LEN] = {};
    std::snprintf(number, sizeof(number), "%u", static_cast<unsigned>(page) + 1);
    bytes.append(number, sizeof(number));
    std::string field(FOOTNOTE_HREF_LEN, '\0');
    field.replace(0, href.size(), href);
    bytes += field;
  }
  put(bytes, tableOffset);
  fake::add(SECTION, bytes);
}

bool read(std::vector<std::pair<uint16_t, FootnoteEntry>>& out) {
  HalFile file;
  return Storage.openFileForRead("TST", SECTION, file) && readFootnoteTable(file, out);
}

class FootnoteTableTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fake::largestBlock = size_t{1} << 30;
    writeSection({{0, "notes.xhtml#n1"}, {4, "notes.xhtml#a-footnote-with-a-name-longer-than-a-short-string"}});
  }
  std::vector<std::pair<uint16_t, FootnoteEntry>> links;
};
}  // namespace

TEST_F(FootnoteTableTest, ReadsEveryLink) {
  ASSERT_TRUE(read(links));
  ASSERT_EQ(links.size(), 2u);
  EXPECT_EQ(links[0].first, 0);
  EXPECT_STREQ(links[0].second.number, "1");
  EXPECT_EQ(links[0].second.href, "notes.xhtml#n1");
  EXPECT_EQ(links[1].first, 4);
  EXPECT_EQ(links[1].second.href, "notes.xhtml#a-footnote-with-a-name-longer-than-a-short-string");
}

TEST_F(FootnoteTableTest, LowMemoryForTheListReadsNothing) {
  fake::largestBlock = 300;
  EXPECT_FALSE(read(links));
  EXPECT_TRUE(links.empty());
  EXPECT_EQ(links.capacity(), 0u);
}

// malloc puts a small block in PSRAM when internal RAM has no room for it.
TEST_F(FootnoteTableTest, AFullInternalHeapReadsIntoPsram) {
  fake::largestBlock = 100;
  fake::psramBlock = size_t{1} << 20;
  EXPECT_TRUE(read(links));
  fake::psramBlock = 0;
  EXPECT_EQ(links.size(), 2u);
}

TEST_F(FootnoteTableTest, LowMemoryForAnHrefReadsNothing) {
  // Room for the list of two links, not for an href.
  fake::largestBlock = 2 * sizeof(links[0]) + 300;
  ASSERT_LT(fake::largestBlock, FOOTNOTE_HREF_LEN + 1 + 256);
  EXPECT_FALSE(read(links));
  EXPECT_TRUE(links.empty());

  // The next menu or panel reads it again.
  fake::largestBlock = size_t{1} << 30;
  EXPECT_TRUE(read(links));
  EXPECT_EQ(links.size(), 2u);
}

TEST_F(FootnoteTableTest, DamagedTableIsRefused) {
  writeSection({});
  EXPECT_TRUE(read(links));
  EXPECT_TRUE(links.empty());

  std::string bytes(40, 'p');
  put(bytes, uint32_t{4000});  // past the end
  fake::add(SECTION, bytes);
  EXPECT_FALSE(read(links));
}
