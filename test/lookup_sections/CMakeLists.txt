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
  COMMENT "Generating i18n keys for LookupSectionsTest"
  VERBATIM
)

add_executable(LookupSectionsTest
  LookupSectionsTest.cpp
  ${I18N_GEN_DIR}/I18nKeys.h
  ${REPO_ROOT}/src/activities/reader/DefinitionTextRenderer.cpp
  ${REPO_ROOT}/src/activities/reader/LookupSections.cpp
  ${REPO_ROOT}/lib/Dict/DictIndex.cpp
  ${REPO_ROOT}/lib/Memory/BlockCache.cpp
  ${REPO_ROOT}/lib/Memory/ResidentFiles.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)

target_include_directories(LookupSectionsTest BEFORE PRIVATE
  ${REPO_ROOT}/lib/AsciiText
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/common/dict
  ${REPO_ROOT}/test/common/hal_storage
  ${REPO_ROOT}/test/common/hal_memory
  ${REPO_ROOT}/test/common/logging
  ${I18N_GEN_DIR}
  ${REPO_ROOT}/src
  ${REPO_ROOT}/src/activities/reader
  ${REPO_ROOT}/lib/Dict
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/hal
)

target_link_libraries(LookupSectionsTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(LookupSectionsTest)
