add_executable(CoverJobHistoryTest CoverJobHistoryTest.cpp)
target_include_directories(CoverJobHistoryTest PRIVATE ../../src)
target_link_libraries(CoverJobHistoryTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(CoverJobHistoryTest)
