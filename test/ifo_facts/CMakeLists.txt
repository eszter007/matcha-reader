add_executable(IfoFactsTest
  IfoFactsTest.cpp
  ${REPO_ROOT}/src/util/IfoFacts.cpp
)
target_include_directories(IfoFactsTest BEFORE PRIVATE
  ${REPO_ROOT}/test/common/hal_storage
  ${REPO_ROOT}/src
)
target_link_libraries(IfoFactsTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(IfoFactsTest)
