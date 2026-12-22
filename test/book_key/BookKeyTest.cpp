#include <HalStorage.h>
#include <gtest/gtest.h>

#include <string>

#include "BookKey.h"

namespace {

const std::string BOOK = "/Books/a.epub";
const std::string KEY = BOOK + ".key";

// The first byte of the stored key, or -1 without one.
int stored() {
  uint8_t key[bookkey::MAX_KEY_LEN];
  int64_t expires = 0;
  return bookkey::read(BOOK, key, &expires) == bookkey::KEY_LEN && expires == 42 ? key[0] : -1;
}
bool store(const uint8_t value) {
  const uint8_t key[bookkey::KEY_LEN] = {value};
  return bookkey::write(BOOK, key, sizeof(key), 42);
}

class BookKeyTest : public testing::Test {
 protected:
  void SetUp() override { fake::reset(); }
};

TEST_F(BookKeyTest, AFailedSaveKeepsTheOldKey) {
  EXPECT_EQ(stored(), -1);
  ASSERT_TRUE(store(1));
  for (std::string* fault : {&fake::failWritePath, &fake::failClosePath, &fake::failRenameFrom}) {
    *fault = KEY + ".tmp";
    EXPECT_FALSE(store(2));
    fault->clear();
    EXPECT_EQ(stored(), 1);
    EXPECT_FALSE(Storage.exists((KEY + ".tmp").c_str()));
    EXPECT_FALSE(Storage.exists((KEY + ".bak").c_str()));
  }
  EXPECT_TRUE(store(2));
  EXPECT_EQ(stored(), 2);
}

// Power lost between the two renames of a save.
TEST_F(BookKeyTest, APowerCutDuringASaveKeepsTheOldKey) {
  ASSERT_TRUE(store(1));
  ASSERT_TRUE(Storage.rename(KEY.c_str(), (KEY + ".bak").c_str()));
  EXPECT_EQ(stored(), 1);
  EXPECT_TRUE(Storage.exists(KEY.c_str()));
}

// Power lost before a save removed its backup.
TEST_F(BookKeyTest, AStaleBackupDoesNotReplaceTheNewerKey) {
  ASSERT_TRUE(store(1));
  ASSERT_TRUE(Storage.rename(KEY.c_str(), (KEY + ".bak").c_str()));
  const auto old = fake::files.at(KEY + ".bak");
  ASSERT_TRUE(store(2));
  fake::files[KEY + ".bak"] = old;
  EXPECT_EQ(stored(), 2);
  fake::failRenameFrom = KEY + ".tmp";
  EXPECT_FALSE(store(3));
  EXPECT_EQ(stored(), 2);
  fake::failRenameFrom.clear();
  EXPECT_TRUE(store(3));
  EXPECT_EQ(stored(), 3);
  EXPECT_FALSE(Storage.exists((KEY + ".bak").c_str()));
}

}  // namespace
