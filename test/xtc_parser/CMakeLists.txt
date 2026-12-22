add_executable(XtcParserTest
  XtcParserTest.cpp
  ${REPO_ROOT}/lib/Xtc/Xtc/XtcParser.cpp
)
target_include_directories(XtcParserTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/lib/Xtc/Xtc
)
target_link_libraries(XtcParserTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(XtcParserTest)

# The cover and thumbnail files, written to real files.
add_executable(XtcCoverTest
  XtcCoverTest.cpp
  ${REPO_ROOT}/lib/Xtc/Xtc.cpp
  ${REPO_ROOT}/lib/Xtc/Xtc/XtcParser.cpp
  ${REPO_ROOT}/lib/FsHelpers/CoverBmpFile.cpp
  ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
  ${REPO_ROOT}/lib/GfxRenderer/BitmapHelpers.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
target_include_directories(XtcCoverTest PRIVATE
  ${REPO_ROOT}/test/common/hal_storage
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/lib/Xtc
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/test/fs_helpers/stubs
  ${REPO_ROOT}/test/gif_support/stubs
  ${REPO_ROOT}/test/chapter_html_slim_parser/stubs
  ${REPO_ROOT}/lib/GfxRenderer
  ${REPO_ROOT}/lib/ImageOps/include
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/Utf8
)
target_link_libraries(XtcCoverTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(XtcCoverTest)
