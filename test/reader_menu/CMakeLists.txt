add_executable(ReaderMenuTest ReaderMenuCursorTest.cpp ReaderPanelControlsTest.cpp)
target_include_directories(ReaderMenuTest PRIVATE ../common/settings ${REPO_ROOT}/src/activities/reader)
target_link_libraries(ReaderMenuTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(ReaderMenuTest)
