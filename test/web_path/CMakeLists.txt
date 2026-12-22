add_executable(WebPathTest
  WebPathTest.cpp
  ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
target_include_directories(WebPathTest PRIVATE
  ${REPO_ROOT}/test/fs_helpers/stubs
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/src
)
target_link_libraries(WebPathTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(WebPathTest)
