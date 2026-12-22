#include <gtest/gtest.h>
#include <util/IfoFacts.h>

#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>

namespace {
size_t largestAllocation = 0;
}

void* operator new(const size_t size) {
  if (size > largestAllocation) largestAllocation = size;
  void* p = std::malloc(size ? size : 1);
  if (!p) std::abort();
  return p;
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

namespace {

IfoFacts factsOf(const std::string& text) {
  std::FILE* data = std::tmpfile();
  std::fwrite(text.data(), 1, text.size(), data);
  std::rewind(data);
  HalFile file(data);
  largestAllocation = 0;
  return readIfoFacts(file);
}

TEST(IfoFacts, ReadsTheHeader) {
  const auto facts = factsOf(
      "StarDict's dict ifo file\nversion=2.4.2\nbookname=Le Petit Larousse\nidxoffsetbits=32\nsametypesequence=h\n");
  EXPECT_EQ(facts.bookName, "Le Petit Larousse");
  EXPECT_TRUE(facts.htmlDefinitions);
  EXPECT_FALSE(facts.offsets64);
  EXPECT_FALSE(facts.inlineTypes);
}

TEST(IfoFacts, LineEndsSpacesAndAMissingLastOne) {
  const auto facts = factsOf("bookname=Duden\r\nidxoffsetbits = 64\r\nsametypesequence=x");
  EXPECT_EQ(facts.bookName, "Duden");
  EXPECT_TRUE(facts.offsets64);
  EXPECT_TRUE(facts.htmlDefinitions);
}

TEST(IfoFacts, OnlyASingleMarkupTypeIsMarkup) {
  EXPECT_FALSE(factsOf("sametypesequence=m\n").htmlDefinitions);
  EXPECT_FALSE(factsOf("sametypesequence=hm\n").htmlDefinitions);
  EXPECT_TRUE(factsOf("bookname=A\n").inlineTypes);
  EXPECT_FALSE(factsOf("").inlineTypes);
}

// The description may name a key, and lines cross the pieces the file is read in.
TEST(IfoFacts, ReadsLongLinesInSmallPieces) {
  const std::string name(150, 'n');
  const auto facts = factsOf("description=a bookname=wrong " + std::string(500, 'd') + "\nbookname=" + name +
                             "=1\nsametypesequence=h\n");
  EXPECT_EQ(facts.bookName, name + "=1");
  EXPECT_TRUE(facts.htmlDefinitions);
  EXPECT_LT(largestAllocation, 512u);  // the name only: a lookup can open a dictionary on a full heap
}

}  // namespace
