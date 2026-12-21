add_executable(ParserRulesTest
  ParserRulesTest.cpp
  ${REPO_ROOT}/lib/Epub/Epub/htmlEntities.cpp
)
target_link_libraries(ParserRulesTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(ParserRulesTest)
