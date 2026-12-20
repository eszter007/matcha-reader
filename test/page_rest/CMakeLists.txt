add_executable(PageRestTest PageRestTest.cpp)
target_include_directories(PageRestTest PRIVATE ${REPO_ROOT}/src/activities/reader)
target_link_libraries(PageRestTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(PageRestTest)
