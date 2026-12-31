#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <memory>
#include <new>
#include <string>
#include <tuple>
#include <vector>

#include "blocks/TextBlock.h"

namespace {

std::string tempPath(const char* name) { return testing::TempDir() + name; }

std::unique_ptr<TextBlock> roundTrip(const TextBlock& block, const char* name) {
  const std::string path = tempPath(name);
  {
    HalFile out;
    EXPECT_TRUE(out.open(path.c_str(), "wb"));
    serialization::BufferedFileWriter buffered(out, 512);
    EXPECT_TRUE(block.serialize(buffered));
    EXPECT_TRUE(buffered.flush());
  }
  HalFile in;
  EXPECT_TRUE(in.open(path.c_str(), "rb"));
  auto restored = TextBlock::deserialize(in);
  std::remove(path.c_str());
  return restored;
}

// A shaped word as the renderer stores it: arbitrary bytes that are not the logical text.
const std::string kShaped = "\xF3\xBE\x80\x80\xF3\xB0\x80\x96";

// Makes the nothrow array allocations fail, as on a full heap.
bool refuseArrays = false;

}  // namespace

void* operator new[](const std::size_t size, const std::nothrow_t&) noexcept {
  return refuseArrays ? nullptr : ::operator new(size, std::nothrow);
}
void operator delete[](void* const block) noexcept { ::operator delete(block); }

TEST(TextBlockDisplay, KeepsLogicalAndDisplayTextApart) {
  const std::vector<std::string> words = {"hello", "\xE0\xA6\x95\xE0\xA6\xBF", "world"};  // hello কি world
  const std::vector<std::string> display = {"", kShaped, ""};
  TextBlock block(words, {0, 50, 90}, {EpdFontFamily::REGULAR, EpdFontFamily::BOLD, EpdFontFamily::REGULAR}, {}, {},
                  BlockStyle(), {}, {}, {}, {}, UINT16_MAX, display);
  ASSERT_TRUE(block.valid());
  EXPECT_STREQ(block.wordText(1), words[1].c_str());
  EXPECT_EQ(block.displayForm(1), kShaped);
  EXPECT_EQ(block.displayForm(0), nullptr);  // no display form: draws the text itself
  EXPECT_EQ(block.displayForm(2), nullptr);

  const auto restored = roundTrip(block, "display.bin");
  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->wordCount(), 3);
  for (uint16_t i = 0; i < 3; i++) {
    EXPECT_STREQ(restored->wordText(i), words[i].c_str());
    EXPECT_STREQ(restored->displayForm(i), block.displayForm(i));
    EXPECT_EQ(restored->wordXpos(i), block.wordXpos(i));
    EXPECT_EQ(restored->wordStyle(i), block.wordStyle(i));
  }
}

TEST(TextBlockDisplay, LinesWithoutComplexScriptStoreNoDisplayRegion) {
  const std::vector<std::string> words = {"plain", "line"};
  TextBlock block(words, {0, 40}, {EpdFontFamily::REGULAR, EpdFontFamily::REGULAR}, {}, {});
  ASSERT_TRUE(block.valid());
  const auto restored = roundTrip(block, "plain.bin");
  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(restored->displayForm(0), nullptr);
  EXPECT_EQ(restored->displayForm(1), nullptr);
}

TEST(TextBlockDisplay, ADropCapComesBackWithItsWord) {
  for (const bool opensWord : {true, false}) {
    TextBlock block({"he", "cat"}, {40, 80}, {EpdFontFamily::REGULAR, EpdFontFamily::REGULAR}, {}, {}, BlockStyle(), {},
                    {}, {}, {}, /*paragraphStartWord=*/0);
    TextBlock::DropCap cap;
    cap.cp = 'T';
    cap.prefixCp = 0x2014;  // —
    cap.scale = 4;
    cap.opensWord = opensWord;
    block.setDropCap(cap);
    const auto restored = roundTrip(block, "drop-cap.bin");
    ASSERT_NE(restored, nullptr);
    EXPECT_EQ(restored->dropCapOpensWord(0), opensWord);
    EXPECT_FALSE(restored->dropCapOpensWord(1));
    EXPECT_EQ(restored->dropCapTextBefore(0), opensWord ? "\xE2\x80\x94T" : "\xE2\x80\x94T ");
  }
  TextBlock plain({"he"}, {0}, {EpdFontFamily::REGULAR}, {}, {});
  EXPECT_EQ(plain.dropCapTextBefore(0), "");
}

TEST(TextBlockDisplay, RoundTripsTheNoGuidelineFlag) {
  for (const bool none : {false, true}) {
    BlockStyle style;
    style.noGuideline = none;
    const auto restored =
        roundTrip(TextBlock({"Title"}, {0}, {EpdFontFamily::REGULAR}, {}, {}, style), "no-guideline.bin");
    ASSERT_NE(restored, nullptr);
    EXPECT_EQ(restored->getBlockStyle().noGuideline, none);
  }
}

TEST(TextBlockDisplay, RejectsACorruptDisplayOffset) {
  const std::vector<std::string> words = {"\xE0\xA6\x95", "\xE0\xA6\x96"};
  TextBlock block(words, {0, 20}, {EpdFontFamily::REGULAR, EpdFontFamily::REGULAR}, {}, {}, BlockStyle(), {}, {}, {},
                  {}, UINT16_MAX, {kShaped, kShaped});
  const std::string path = tempPath("corrupt.bin");
  {
    HalFile out;
    ASSERT_TRUE(out.open(path.c_str(), "wb"));
    serialization::BufferedFileWriter buffered(out, 512);
    ASSERT_TRUE(block.serialize(buffered));
    ASSERT_TRUE(buffered.flush());
  }
  // Header: wordCount(2) flags(1) textBytes(2) paragraphStartWord(2) displayBytes(2); then
  // sourceRanges[2], textOff[2], xpos[2], displayOff[2].
  std::FILE* f = std::fopen(path.c_str(), "r+b");
  ASSERT_NE(f, nullptr);
  const long displayOff1 = 9 + 2 * 8 + 2 * 2 + 2 * 2 + 2;
  std::fseek(f, displayOff1, SEEK_SET);
  const uint8_t bad[2] = {3, 0};  // points into the middle of the first entry
  std::fwrite(bad, 1, 2, f);
  std::fclose(f);

  HalFile in;
  ASSERT_TRUE(in.open(path.c_str(), "rb"));
  EXPECT_EQ(TextBlock::deserialize(in), nullptr);
  std::remove(path.c_str());
}

TEST(TextBlockDisplay, TellsLowMemoryFromADamagedRecord) {
  const std::vector<std::string> words = {"abc", "def"};
  const TextBlock block(words, {0, 20}, {EpdFontFamily::REGULAR, EpdFontFamily::REGULAR}, {}, {}, BlockStyle(), {});
  const std::string path = tempPath("low-memory.bin");
  {
    HalFile out;
    ASSERT_TRUE(out.open(path.c_str(), "wb"));
    serialization::BufferedFileWriter buffered(out, 512);
    ASSERT_TRUE(block.serialize(buffered));
    ASSERT_TRUE(buffered.flush());
  }
  bool lowMemory = false;
  {
    HalFile in;
    ASSERT_TRUE(in.open(path.c_str(), "rb"));
    refuseArrays = true;
    const auto restored = TextBlock::deserialize(in, &lowMemory);
    refuseArrays = false;
    EXPECT_EQ(restored, nullptr);
    EXPECT_TRUE(lowMemory);
  }
  std::filesystem::resize_file(path, 12);
  lowMemory = false;
  {
    HalFile in;
    ASSERT_TRUE(in.open(path.c_str(), "rb"));
    EXPECT_EQ(TextBlock::deserialize(in, &lowMemory), nullptr);
    EXPECT_FALSE(lowMemory);
  }
  // 9000 words and 60000 bytes of text: no line is that long.
  const uint8_t header[7] = {0x28, 0x23, 0, 0x60, 0xEA, 0xFF, 0xFF};
  {
    HalFile out;
    ASSERT_TRUE(out.open(path.c_str(), "wb"));
    out.write(header, sizeof(header));
  }
  HalFile in;
  ASSERT_TRUE(in.open(path.c_str(), "rb"));
  refuseArrays = true;
  EXPECT_EQ(TextBlock::deserialize(in, &lowMemory), nullptr);
  refuseArrays = false;
  EXPECT_FALSE(lowMemory);
  std::remove(path.c_str());
}

TEST(TextBlockDisplay, ALineCutShortIsNotLowMemory) {
  const TextBlock block({"abc", "def"}, {0, 20}, {EpdFontFamily::REGULAR, EpdFontFamily::REGULAR}, {}, {}, BlockStyle(),
                        {});
  const std::string path = tempPath("cut-short.bin");
  {
    HalFile out;
    ASSERT_TRUE(out.open(path.c_str(), "wb"));
    serialization::BufferedFileWriter buffered(out, 512);
    ASSERT_TRUE(block.serialize(buffered));
    ASSERT_TRUE(buffered.flush());
  }
  // The file ends inside the line's text, and the heap cannot hold it either.
  std::filesystem::resize_file(path, 12);
  HalFile in;
  ASSERT_TRUE(in.open(path.c_str(), "rb"));
  bool lowMemory = false;
  refuseArrays = true;
  EXPECT_EQ(TextBlock::deserialize(in, &lowMemory), nullptr);
  refuseArrays = false;
  EXPECT_FALSE(lowMemory);
  std::remove(path.c_str());
}

TEST(TextBlockDisplay, AnyFailedReadFailsTheLine) {
  const TextBlock block({"abc", "def"}, {0, 20}, {EpdFontFamily::REGULAR, EpdFontFamily::REGULAR}, {}, {}, BlockStyle(),
                        {"", "ruby"});
  const std::string path = tempPath("read-error.bin");
  {
    HalFile out;
    ASSERT_TRUE(out.open(path.c_str(), "wb"));
    serialization::BufferedFileWriter buffered(out, 512);
    ASSERT_TRUE(block.serialize(buffered));
    ASSERT_TRUE(buffered.flush());
  }
  int reads = 0;
  for (;; ++reads) {
    HalFile in;
    ASSERT_TRUE(in.open(path.c_str(), "rb"));
    HalFileTest::readsUntilFailure = reads;
    const auto restored = TextBlock::deserialize(in);
    const bool failed = HalFileTest::readsUntilFailure < 0;
    HalFileTest::readsUntilFailure = -1;
    if (!failed) {
      EXPECT_NE(restored, nullptr);
      break;
    }
    EXPECT_EQ(restored, nullptr) << "read " << reads;
  }
  EXPECT_GT(reads, 25);
  std::remove(path.c_str());
}

TEST(TextBlockDisplay, ComplexScriptLineWithNothingToRedrawRoundTrips) {
  // An Indic line whose words all draw as their own text (unshaped, with no
  // vowel sign to reorder): the display vector exists but every entry is empty.
  const std::vector<std::string> words = {"\xE0\xA4\x95\xE0\xA5\x80", "\xE0\xA4\xB9\xE0\xA5\x88"};  // की है
  TextBlock block(words, {0, 30}, {EpdFontFamily::REGULAR, EpdFontFamily::REGULAR}, {}, {}, BlockStyle(), {}, {}, {},
                  {}, UINT16_MAX, {"", ""});
  ASSERT_TRUE(block.valid());
  const auto restored = roundTrip(block, "empty-display.bin");
  ASSERT_NE(restored, nullptr) << "a line with no display forms must not store an empty display region";
  EXPECT_EQ(restored->displayForm(0), nullptr);
  EXPECT_EQ(restored->displayForm(1), nullptr);
}

TEST(TextBlockDisplay, FocusSplitWordsDrawTheirLogicalText) {
  // A corrupt cache can pair a focus boundary with a display form shorter than
  // the boundary; the split must still index the logical text.
  const std::vector<std::string> words = {"abcdef"};
  TextBlock block(words, {0}, {EpdFontFamily::REGULAR}, {3}, {24}, BlockStyle(), {}, {}, {}, {}, UINT16_MAX, {"x"});
  ASSERT_TRUE(block.valid());
  GfxRenderer renderer;
  block.render(renderer, 0, 0, 0);
  ASSERT_EQ(renderer.textDraws.size(), 2u);
  EXPECT_EQ(renderer.textDraws[0].text, "abc");
  EXPECT_EQ(renderer.textDraws[1].text, "def");
}

TEST(TextBlockDisplay, RenderDrawsTheStoredDisplayForm) {
  const std::vector<std::string> words = {"hello", "\xE0\xA6\x95\xE0\xA6\xBF"};
  TextBlock block(words, {0, 50}, {EpdFontFamily::REGULAR, EpdFontFamily::REGULAR}, {}, {}, BlockStyle(), {}, {}, {},
                  {}, UINT16_MAX, {"", kShaped});
  ASSERT_TRUE(block.valid());
  GfxRenderer renderer;
  block.render(renderer, 0, 0, 0);
  ASSERT_EQ(renderer.textDraws.size(), 2u);
  EXPECT_EQ(renderer.textDraws[0].text, "hello");
  EXPECT_EQ(renderer.textDraws[1].text, kShaped);
}

// Gray strip passes skip a line whose ink cannot reach the active band. The fixture ascender
// is 12 px, so a line at y=100 can ink from y=88 (a raised combining mark) down to y=136.
TEST(TextBlockDisplay, StripPassSkipsAnOutOfBandLine) {
  TextBlock block({"word"}, {0}, {EpdFontFamily::REGULAR}, {}, {});
  ASSERT_TRUE(block.valid());
  GfxRenderer renderer;
  renderer.strip = GfxRenderer::StripBand{0, 300, 480, 340};
  block.render(renderer, 0, 0, 100);
  EXPECT_TRUE(renderer.textDraws.empty());
}

TEST(TextBlockDisplay, StripPassDrawsALineWhoseRaisedMarksReachTheBand) {
  TextBlock block({"word"}, {0}, {EpdFontFamily::REGULAR}, {}, {});
  ASSERT_TRUE(block.valid());
  GfxRenderer renderer;
  renderer.strip = GfxRenderer::StripBand{0, 80, 480, 89};
  block.render(renderer, 0, 0, 100);
  EXPECT_EQ(renderer.textDraws.size(), 1u);
}

TEST(TextBlockDisplay, StripPassDrawsHangingIndentInkLeftOfTheBlock) {
  // A negative text-indent puts the first word left of the block's x.
  TextBlock block({"word"}, {-20}, {EpdFontFamily::REGULAR}, {}, {});
  ASSERT_TRUE(block.valid());
  GfxRenderer renderer;
  renderer.strip = GfxRenderer::StripBand{0, 0, 10, 800};
  block.render(renderer, 0, 20, 100);
  EXPECT_EQ(renderer.textDraws.size(), 1u);
}

class TextBlockDisplayLayout : public testing::TestWithParam<std::tuple<uint16_t, bool>> {};

TEST_P(TextBlockDisplayLayout, RoundTripsDisplayFormsWithOptionalFocusArrays) {
  const auto [count, hasFocus] = GetParam();
  const std::vector<std::string> words(count, "abcdef");
  std::vector<std::string> display(count);
  std::vector<int16_t> positions(count);
  const std::vector<EpdFontFamily::Style> styles(count, EpdFontFamily::BOLD);
  const std::vector<uint8_t> boundaries(hasFocus ? count : 0, 0);
  const std::vector<uint16_t> splits(hasFocus ? count : 0, 12);
  for (uint16_t i = 0; i < count; ++i) {
    if (i % 2 == 0) display[i] = kShaped + std::to_string(i);
    positions[i] = i * 20;
  }
  TextBlock block(words, positions, styles, boundaries, splits, BlockStyle(), {}, {}, {}, {}, UINT16_MAX, display);
  ASSERT_TRUE(block.valid());
  const std::string name = "display-layout-" + std::to_string(count) + (hasFocus ? "-focus.bin" : ".bin");
  const auto restored = roundTrip(block, name.c_str());
  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->wordCount(), count);
  for (const TextBlock* candidate : {&block, restored.get()}) {
    for (uint16_t i = 0; i < count; ++i) {
      EXPECT_STREQ(candidate->wordText(i), words[i].c_str());
      EXPECT_STREQ(candidate->displayForm(i), display[i].empty() ? nullptr : display[i].c_str());
      EXPECT_EQ(candidate->wordXpos(i), positions[i]);
      EXPECT_EQ(candidate->wordStyle(i), styles[i]);
      EXPECT_EQ(candidate->focusBoundary(i), 0);
      EXPECT_EQ(candidate->focusSplitX(i), hasFocus ? 12 : 0);
    }
  }
}

INSTANTIATE_TEST_SUITE_P(WordCounts, TextBlockDisplayLayout,
                         testing::Combine(testing::Values<uint16_t>(1, 2, 3, 4), testing::Bool()));

TEST(TextBlockFontIds, AHashNeverReadsAsASizeTag) {
  for (const int32_t tag : {0, -1, -256, -512, TextBlock::familyScaleTag(1, 128), TextBlock::familyScaleTag(31, 512)}) {
    const int id = TextBlock::wordFontId(static_cast<uint32_t>(tag));
    EXPECT_NE(id, 0);
    EXPECT_EQ(TextBlock::fontOfSlot(id), id);
  }
  EXPECT_EQ(TextBlock::wordFontId(12345), 12345);
}
