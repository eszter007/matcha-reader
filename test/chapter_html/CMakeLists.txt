add_executable(ChapterHtmlTest
  ChapterHtmlTest.cpp
  ${REPO_ROOT}/lib/Epub/Epub/ChapterHtml.cpp
)
target_include_directories(ChapterHtmlTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/content_cache/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/lib/Epub/Epub
)
target_link_libraries(ChapterHtmlTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(ChapterHtmlTest)
