add_executable(FootnoteTextTest
  FootnoteTextTest.cpp
  ${REPO_ROOT}/src/activities/reader/FootnoteTextExtractor.cpp
  ${REPO_ROOT}/lib/Epub/Epub/ChapterHtml.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
  ${REPO_ROOT}/lib/expat/xmlparse.c
  ${REPO_ROOT}/lib/expat/xmlrole.c
  ${REPO_ROOT}/lib/expat/xmltok.c
)
target_include_directories(FootnoteTextTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/content_cache/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/expat
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/src
)
target_compile_definitions(FootnoteTextTest PRIVATE XML_GE=0 XML_CONTEXT_BYTES=1024)
target_link_libraries(FootnoteTextTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(FootnoteTextTest)
