FetchContent_GetProperties(arduinojson)
add_executable(PluginFetchRequestTest
  PluginFetchRequestTest.cpp
  ${REPO_ROOT}/src/network/PluginFetchRequest.cpp
)
target_include_directories(PluginFetchRequestTest SYSTEM PRIVATE ${arduinojson_SOURCE_DIR}/src)
target_include_directories(PluginFetchRequestTest PRIVATE ${REPO_ROOT}/src)
target_link_libraries(PluginFetchRequestTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(PluginFetchRequestTest)
