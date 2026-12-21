add_executable(FontUploadTest
  FontUploadTest.cpp
  ${REPO_ROOT}/src/network/FontUpload.cpp
  ${REPO_ROOT}/lib/EpdFont/SdCardFontRegistry.cpp
)
# The in-memory HalStorage of the library builder tests. It is listed last so the real Memory.h wins.
target_include_directories(FontUploadTest PRIVATE
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/lib/FsHelpers
)
target_link_libraries(FontUploadTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(FontUploadTest)
