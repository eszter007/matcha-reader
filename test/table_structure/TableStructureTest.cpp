#include <Epub/Epub/TableStructure.h>
#include <gtest/gtest.h>

namespace {
TableStructure::Span cell(TableStructure& table, const char* columns, const char* rows) {
  const char* atts[] = {"colspan", columns, "ROWSPAN", rows, nullptr};
  return table.openCell(atts);
}
}  // namespace

TEST(TableStructure, TagsInEitherCase) {
  EXPECT_TRUE(TableStructure::isCell("td"));
  EXPECT_TRUE(TableStructure::isCell("TH"));
  EXPECT_TRUE(TableStructure::isHeaderCell("th"));
  EXPECT_FALSE(TableStructure::isHeaderCell("td"));
  EXPECT_TRUE(TableStructure::isPart("TR"));
  EXPECT_FALSE(TableStructure::isPart("caption"));
}

TEST(TableStructure, ATableInACellStaysInThatCell) {
  TableStructure table;
  table.openTable();
  table.openRow();
  table.openCell(nullptr);
  table.openTable();
  EXPECT_EQ(table.depth(), 2);
  table.closeTable();
  EXPECT_EQ(table.depth(), 1);
  EXPECT_TRUE(table.inCell());
  table.closeTable();
  EXPECT_FALSE(table.isOpen());
  EXPECT_FALSE(table.inCell());
  table.closeTable();
  EXPECT_EQ(table.depth(), 0);
}

TEST(TableStructure, SpansAreNumbersOrOne) {
  TableStructure table;
  table.openTable();
  EXPECT_EQ(cell(table, "3", "2").columns, 3);
  EXPECT_EQ(cell(table, "x", "").columns, 1);
  EXPECT_EQ(cell(table, "x", "").rows, 1);
  EXPECT_EQ(cell(table, "-2", "70000").columns, 1);
  EXPECT_EQ(cell(table, "1", "70000").rows, UINT16_MAX);
  EXPECT_EQ(cell(table, "0", "1").columns, UINT16_MAX);
}

TEST(TableStructure, ACellReachesIntoTheRowsItSpans) {
  TableStructure table;
  table.openTable();
  EXPECT_FALSE(table.openRow());
  cell(table, "1", "3");
  cell(table, "1", "2");
  EXPECT_TRUE(table.openRow());
  EXPECT_TRUE(table.openRow());
  EXPECT_FALSE(table.openRow());
  cell(table, "1", "0");  // to the last row
  EXPECT_TRUE(table.openRow());
  EXPECT_TRUE(table.openRow());
}
