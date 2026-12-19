add_executable(PageLinkTest PageLinkTest.cpp EpubLinkTest.cpp ${REPO_ROOT}/lib/Utf8/Utf8.cpp)
target_include_directories(PageLinkTest PRIVATE ${REPO_ROOT}/lib/Utf8)
target_link_libraries(PageLinkTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(PageLinkTest)
