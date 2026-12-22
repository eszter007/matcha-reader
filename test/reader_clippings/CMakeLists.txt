# The message ids come from the translation YAML, as in reading_stats.
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(I18N_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/i18n)
file(GLOB I18N_TRANSLATIONS ${REPO_ROOT}/lib/I18n/translations/*.yaml)

add_custom_command(
  OUTPUT ${I18N_GEN_DIR}/I18nKeys.h
  COMMAND ${CMAKE_COMMAND} -E make_directory ${I18N_GEN_DIR}
  COMMAND ${Python3_EXECUTABLE} ${REPO_ROOT}/scripts/gen_i18n.py
          ${REPO_ROOT}/lib/I18n/translations ${I18N_GEN_DIR}
  DEPENDS ${REPO_ROOT}/scripts/gen_i18n.py ${I18N_TRANSLATIONS}
  COMMENT "Generating i18n keys for ReaderClippingsTest"
  VERBATIM
)

add_executable(ReaderClippingsTest
  ReaderClippingsTest.cpp
  LineWordBoxesTest.cpp
  LookupTailTest.cpp
  PageTapTextTest.cpp
  ReaderPageLinksTest.cpp
  ${I18N_GEN_DIR}/I18nKeys.h
  ${REPO_ROOT}/src/ClippingStore.cpp
  ${REPO_ROOT}/src/activities/reader/ReaderClippings.cpp
  ${REPO_ROOT}/src/clippings/LineWordBoxes.cpp
  ${REPO_ROOT}/src/activities/reader/LookupTail.cpp
  ${REPO_ROOT}/src/activities/reader/ReaderPageLinks.cpp
  ${REPO_ROOT}/src/activities/reader/PageTapText.cpp
  ${REPO_ROOT}/src/activities/reader/VerticalClipCells.cpp
  ${REPO_ROOT}/lib/Epub/Epub/BookFontMap.cpp
  ${REPO_ROOT}/lib/Epub/Epub/CjkBreaks.cpp
  ${REPO_ROOT}/lib/Epub/Epub/hyphenation/HyphenationCommon.cpp
  ${REPO_ROOT}/lib/Epub/Epub/Kinsoku.cpp
  ${REPO_ROOT}/lib/Epub/Epub/Page.cpp
  ${REPO_ROOT}/lib/Epub/Epub/VerticalParsedText.cpp
  ${REPO_ROOT}/lib/Epub/Epub/blocks/TextBlock.cpp
  ${REPO_ROOT}/lib/MiniBidi/BidiUtils.cpp
  ${REPO_ROOT}/lib/MiniBidi/minibidi.c
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)

target_include_directories(ReaderClippingsTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/test/clipping_store/stubs
  ${REPO_ROOT}/test/chapter_html_slim_parser/stubs
  ${REPO_ROOT}/test/vertical_page_break/stubs
  ${REPO_ROOT}/test/common/hal_memory
  ${I18N_GEN_DIR}
  ${REPO_ROOT}/src
  ${REPO_ROOT}/src/activities/reader
  ${REPO_ROOT}/lib
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/Epub/Epub
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/MiniBidi
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/Dict
)

target_link_libraries(ReaderClippingsTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ReaderClippingsTest)
