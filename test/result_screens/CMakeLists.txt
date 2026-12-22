add_executable(ResultScreensTest ResultScreensTest.cpp)
target_include_directories(ResultScreensTest PRIVATE stubs ../../src)
target_link_libraries(ResultScreensTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(ResultScreensTest)
