add_executable(HtmlClassScanTest
  HtmlClassScanTest.cpp
  ${REPO_ROOT}/lib/Epub/Epub/HtmlClassScan.cpp
)

target_include_directories(HtmlClassScanTest PRIVATE
  ${REPO_ROOT}/test/common/hal_storage
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/Utf8
)

target_link_libraries(HtmlClassScanTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(HtmlClassScanTest)
