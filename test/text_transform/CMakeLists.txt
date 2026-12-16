add_executable(TextTransformTest TextTransformTest.cpp ${REPO_ROOT}/lib/Utf8/Utf8.cpp)
target_include_directories(TextTransformTest PRIVATE
  ${REPO_ROOT}/lib/Epub/Epub
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/Utf8)
target_link_libraries(TextTransformTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(TextTransformTest)
