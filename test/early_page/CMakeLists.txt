add_executable(EarlyPageTest EarlyPageTest.cpp)
target_include_directories(EarlyPageTest PRIVATE ${REPO_ROOT}/src/activities/reader)
target_link_libraries(EarlyPageTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(EarlyPageTest)
