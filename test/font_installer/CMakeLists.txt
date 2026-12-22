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

# The TrueType download path, compiled only on boards with PSRAM.
add_executable(VectorFontInstallerTest
  VectorFontInstallerTest.cpp
  ${REPO_ROOT}/src/FontInstaller.cpp
  ${REPO_ROOT}/lib/EpdFont/SdCardFontRegistry.cpp
)
target_compile_definitions(VectorFontInstallerTest PRIVATE BOARD_HAS_PSRAM)
target_include_directories(VectorFontInstallerTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/vector_stubs
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/sd_font_registry/stubs
  ${REPO_ROOT}/test/common/settings
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/lib/FsHelpers
)
target_link_libraries(VectorFontInstallerTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(VectorFontInstallerTest)

# The download of one TTF file: HttpDownloader with a scripted server, then FontInstaller.
add_executable(FontDownloadFlowTest
  FontDownloadFlowTest.cpp
  ${REPO_ROOT}/src/network/HttpDownloader.cpp
  ${REPO_ROOT}/src/FontInstaller.cpp
  ${REPO_ROOT}/lib/EpdFont/SdCardFontRegistry.cpp
)
target_compile_definitions(FontDownloadFlowTest PRIVATE BOARD_HAS_PSRAM CROSSPOINT_VERSION="test")
target_include_directories(FontDownloadFlowTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/download_stubs
  ${CMAKE_CURRENT_SOURCE_DIR}/vector_stubs
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/sd_font_registry/stubs
  ${REPO_ROOT}/test/common/settings
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/lib/FsHelpers
)
target_link_libraries(FontDownloadFlowTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(FontDownloadFlowTest)
