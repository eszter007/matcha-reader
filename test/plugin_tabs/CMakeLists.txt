add_executable(PluginTabsTest PluginTabsTest.cpp ${REPO_ROOT}/src/util/PluginTabs.cpp)
target_compile_definitions(PluginTabsTest PRIVATE CROSSPOINT_DESSEN_APPS=1)
target_include_directories(PluginTabsTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/plugin_event_budget/stubs
  ${REPO_ROOT}/src
)
target_link_libraries(PluginTabsTest PRIVATE crosspoint_test_common plugin_event_budget_arduinojson GTest::gtest_main)
gtest_discover_tests(PluginTabsTest)
