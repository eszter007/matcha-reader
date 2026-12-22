add_executable(UsedSpaceTrackerTest
  UsedSpaceTrackerTest.cpp
)

target_include_directories(UsedSpaceTrackerTest PRIVATE
  ${REPO_ROOT}/lib/hal
)

target_link_libraries(UsedSpaceTrackerTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(UsedSpaceTrackerTest)
