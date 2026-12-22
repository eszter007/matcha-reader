add_executable(GeminiConfigTest
  GeminiConfigTest.cpp
  ${REPO_ROOT}/src/util/GeminiConfig.cpp
  ${REPO_ROOT}/lib/FsHelpers/StagedFile.cpp
  ${REPO_ROOT}/lib/hal/SdSystemDir.cpp
)
# The stubs come first: lib/hal has the device's HalStorage.h.
target_include_directories(GeminiConfigTest BEFORE PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/hal
  ${REPO_ROOT}/src
)
target_link_libraries(GeminiConfigTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(GeminiConfigTest)
