add_executable(FootnoteTableTest FootnoteTableTest.cpp)
# The in-memory HalStorage of the library builder tests, and a HalMemory whose free block the test sets.
target_include_directories(FootnoteTableTest PRIVATE
  ${REPO_ROOT}/test/common/hal_memory
  ${REPO_ROOT}/lib/Epub/Epub
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
)
target_link_libraries(FootnoteTableTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(FootnoteTableTest)
