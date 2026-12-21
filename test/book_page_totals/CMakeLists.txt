add_executable(BookPageTotalsTest
  BookPageTotalsTest.cpp
  ${REPO_ROOT}/src/activities/reader/BookPageTotals.cpp
)
# The stubs come first: they replace the book, its page caches and the SD card.
target_include_directories(BookPageTotalsTest BEFORE PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/src/activities/reader
  ${REPO_ROOT}/lib/FsHelpers
)
target_link_libraries(BookPageTotalsTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(BookPageTotalsTest)
