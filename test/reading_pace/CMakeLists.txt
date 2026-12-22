add_executable(ReadingPaceTest
  ReadingPaceTest.cpp
  ${REPO_ROOT}/src/activities/reader/ReadingPace.cpp
  ${REPO_ROOT}/lib/FsHelpers/StagedFile.cpp
)

# Host stand-ins for <HalStorage.h> and <Logging.h>.
target_include_directories(ReadingPaceTest BEFORE PRIVATE
  ${REPO_ROOT}/test/common/hal_storage
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/src/activities/reader
)

target_link_libraries(ReadingPaceTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ReadingPaceTest)
