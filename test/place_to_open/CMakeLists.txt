add_executable(PlaceToOpenTest PlaceToOpenTest.cpp)
target_include_directories(PlaceToOpenTest PRIVATE ${REPO_ROOT}/src/activities/reader)
target_link_libraries(PlaceToOpenTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(PlaceToOpenTest)
