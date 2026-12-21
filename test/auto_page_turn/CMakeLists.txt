add_executable(AutoPageTurnTest AutoPageTurnTest.cpp)
target_include_directories(AutoPageTurnTest BEFORE PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src/activities/reader
)
target_link_libraries(AutoPageTurnTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(AutoPageTurnTest)
