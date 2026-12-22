add_executable(BookKeyTest
  BookKeyTest.cpp
  ${REPO_ROOT}/lib/Epub/BookKey.cpp
  ${REPO_ROOT}/lib/FsHelpers/StagedFile.cpp
)
target_include_directories(BookKeyTest BEFORE PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/Memory
)
target_link_libraries(BookKeyTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(BookKeyTest)
