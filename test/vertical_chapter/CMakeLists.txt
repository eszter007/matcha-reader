add_executable(VerticalChapterTest
  VerticalChapterTest.cpp
  PagedChapterTest.cpp
  ${REPO_ROOT}/test/layout_snapshot/LayoutLinkStubs.cpp
  ${REPO_ROOT}/lib/Epub/Epub/ChapterCss.cpp
  ${REPO_ROOT}/lib/Epub/Epub/ChapterSource.cpp
  ${REPO_ROOT}/lib/Epub/Epub/ChapterHtml.cpp
  ${REPO_ROOT}/lib/Epub/Epub/HtmlClassScan.cpp
  ${REPO_ROOT}/lib/Epub/Epub/parsers/ChapterHtmlReader.cpp
  ${REPO_ROOT}/lib/Epub/Epub/VerticalSection.cpp
  ${REPO_ROOT}/lib/Epub/Epub/htmlEntities.cpp
  ${REPO_ROOT}/lib/Epub/Epub/VerticalParsedText.cpp
  ${REPO_ROOT}/lib/Epub/Epub/VerticalLayout.cpp
  ${REPO_ROOT}/lib/Epub/Epub/BookFontMap.cpp
  ${REPO_ROOT}/lib/Epub/Epub/Kinsoku.cpp
  ${REPO_ROOT}/lib/Epub/Epub/PageTextExtractor.cpp
  ${REPO_ROOT}/lib/Epub/Epub/ReaderFontScale.cpp
  ${REPO_ROOT}/lib/Epub/Epub/RubyGlossary.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/ImageDimsProbe.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/ImageToFramebufferDecoder.cpp
  ${REPO_ROOT}/lib/Epub/Epub/css/CssParser.cpp
  ${REPO_ROOT}/lib/Epub/Epub/css/VerticalBlockStyle.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
  ${REPO_ROOT}/src/activities/reader/VerticalClipCells.cpp
  ${REPO_ROOT}/src/activities/reader/VerticalTextSearch.cpp
)

target_include_directories(VerticalChapterTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/chapter_html_slim_parser/stubs
  ${REPO_ROOT}/test/common/hal_storage
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/test/vertical_page_break/stubs
  ${REPO_ROOT}/test/common/hal_memory
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/Epub/Epub
  ${REPO_ROOT}/lib/AsciiText
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/lib/XmlParserUtils
)

target_link_libraries(VerticalChapterTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
  expat
)

gtest_discover_tests(VerticalChapterTest)
