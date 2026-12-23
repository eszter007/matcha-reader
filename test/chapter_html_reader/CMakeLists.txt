add_executable(ChapterHtmlReaderTest
  ChapterHtmlReaderTest.cpp
  ${REPO_ROOT}/lib/Epub/Epub/parsers/AnchorTextOffset.cpp
  ${REPO_ROOT}/lib/Epub/Epub/parsers/ChapterHtmlReader.cpp
  ${REPO_ROOT}/lib/Epub/Epub/htmlEntities.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)

target_include_directories(ChapterHtmlReaderTest PRIVATE
  ${REPO_ROOT}/test/vertical_chapter/stubs
  ${REPO_ROOT}/test/common/hal_storage
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/test/chapter_html_slim_parser/stubs
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/Epub/Epub
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/XmlParserUtils
)

target_link_libraries(ChapterHtmlReaderTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
  expat
)

gtest_discover_tests(ChapterHtmlReaderTest)
