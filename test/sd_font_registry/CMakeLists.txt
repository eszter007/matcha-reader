add_executable(SdFontRegistryTest
  SdFontRegistryTest.cpp
  ${REPO_ROOT}/lib/EpdFont/SdCardFontRegistry.cpp
)
# The library builder's in-memory HalStorage already enumerates directories,
# which is all the registry scan needs. Its directory is listed last so the
# real Memory.h (the registry needs shrinkToFit) wins over the stub there.
target_include_directories(SdFontRegistryTest PRIVATE
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
)
target_link_libraries(SdFontRegistryTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(SdFontRegistryTest)

add_executable(VectorFontRegistryTest
  VectorFontRegistryFileNames.cpp
  VectorFontRegistryStyleSelection.cpp
  VectorFontRegistryBuiltins.cpp
  ${REPO_ROOT}/lib/EpdFont/SdCardFontRegistry.cpp
  ${REPO_ROOT}/src/ReaderFontSizes.cpp
)
target_compile_definitions(VectorFontRegistryTest PRIVATE BOARD_HAS_PSRAM)
target_include_directories(VectorFontRegistryTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
)
target_link_libraries(VectorFontRegistryTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(VectorFontRegistryTest)
