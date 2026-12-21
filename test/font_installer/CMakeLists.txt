add_executable(FontInstallerTest
  FontInstallerTest.cpp
  ${REPO_ROOT}/src/FontInstaller.cpp
  ${REPO_ROOT}/lib/EpdFont/SdCardFontRegistry.cpp
)
# The in-memory HalStorage of the library builder tests. It is listed last so the real Memory.h wins.
target_include_directories(FontInstallerTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/common/settings
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/lib/FsHelpers
)
target_link_libraries(FontInstallerTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(FontInstallerTest)
