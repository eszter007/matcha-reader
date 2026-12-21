add_executable(ParserRulesTest
  ParserRulesTest.cpp
  ${REPO_ROOT}/lib/Epub/Epub/htmlEntities.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
target_include_directories(ParserRulesTest PRIVATE ${REPO_ROOT}/lib/Utf8)
target_link_libraries(ParserRulesTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(ParserRulesTest)
