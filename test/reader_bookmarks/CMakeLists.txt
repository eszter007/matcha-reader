# The message ids come from the translation YAML, as in reader_clippings.
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(I18N_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/i18n)
file(GLOB I18N_TRANSLATIONS ${REPO_ROOT}/lib/I18n/translations/*.yaml)

add_custom_command(
  OUTPUT ${I18N_GEN_DIR}/I18nKeys.h
  COMMAND ${CMAKE_COMMAND} -E make_directory ${I18N_GEN_DIR}
  COMMAND ${Python3_EXECUTABLE} ${REPO_ROOT}/scripts/gen_i18n.py
          ${REPO_ROOT}/lib/I18n/translations ${I18N_GEN_DIR}
  DEPENDS ${REPO_ROOT}/scripts/gen_i18n.py ${I18N_TRANSLATIONS}
  COMMENT "Generating i18n keys for ReaderBookmarksTest"
  VERBATIM
)

# BookmarkFile is replaced by an in-memory fake in the test.
add_executable(ReaderBookmarksTest
  ReaderBookmarksTest.cpp
  ${I18N_GEN_DIR}/I18nKeys.h
  ${REPO_ROOT}/src/activities/reader/ReaderBookmarks.cpp
)

target_include_directories(ReaderBookmarksTest PRIVATE
  ${REPO_ROOT}/test/reader_clippings/stubs
  ${I18N_GEN_DIR}
  ${REPO_ROOT}/src
  ${REPO_ROOT}/src/activities/reader
)

target_link_libraries(ReaderBookmarksTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ReaderBookmarksTest)
