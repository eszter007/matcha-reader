# The menu labels use the English strings generated from the translation YAML, as in reading_stats.
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(I18N_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/i18n)
file(GLOB I18N_TRANSLATIONS ${REPO_ROOT}/lib/I18n/translations/*.yaml)

add_custom_command(
  OUTPUT ${I18N_GEN_DIR}/I18nStrings.cpp ${I18N_GEN_DIR}/I18nStrings.h ${I18N_GEN_DIR}/I18nKeys.h
  COMMAND ${CMAKE_COMMAND} -E make_directory ${I18N_GEN_DIR}
  COMMAND ${Python3_EXECUTABLE} ${REPO_ROOT}/scripts/gen_i18n.py
          ${REPO_ROOT}/lib/I18n/translations ${I18N_GEN_DIR}
  DEPENDS ${REPO_ROOT}/scripts/gen_i18n.py ${I18N_TRANSLATIONS}
  COMMENT "Generating i18n tables for ReaderPlacesTest"
  VERBATIM
)

add_executable(ReaderPlacesTest
  ReaderPlacesTest.cpp
  ${REPO_ROOT}/src/activities/reader/ReaderPlaces.cpp
  ${REPO_ROOT}/src/util/RecentPages.cpp
  ${REPO_ROOT}/lib/FsHelpers/StagedFile.cpp
  ${REPO_ROOT}/lib/I18n/I18n.cpp
  ${I18N_GEN_DIR}/I18nStrings.cpp
)

target_include_directories(ReaderPlacesTest BEFORE PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/common/settings
  ${REPO_ROOT}/test/reader_clippings/stubs
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
  ${I18N_GEN_DIR}
  ${REPO_ROOT}/src
  ${REPO_ROOT}/src/activities/reader
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/I18n
  ${REPO_ROOT}/lib/Memory
)

target_link_libraries(ReaderPlacesTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ReaderPlacesTest)
