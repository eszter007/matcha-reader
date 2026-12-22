# The picture page over the real gray pass. The book's stand-ins come from reader_tail.
add_executable(ReaderImagePageTest
  ReaderImagePageTest.cpp
  ${REPO_ROOT}/src/activities/reader/ReaderGrayPass.cpp
  ${REPO_ROOT}/src/activities/reader/ReaderImagePage.cpp
  ${REPO_ROOT}/src/activities/reader/RenderYield.cpp
)
target_include_directories(ReaderImagePageTest BEFORE PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/src/activities/reader
  ${REPO_ROOT}/lib/hal
  ${REPO_ROOT}/test/reader_tail/stubs
)
target_link_libraries(ReaderImagePageTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(ReaderImagePageTest)

# Once as the boards without PSRAM build it and once as the boards with PSRAM do.
foreach(variant Internal Psram)
  set(target ReaderGrayPass${variant}Test)
  add_executable(${target}
    ReaderGrayPassTest.cpp
    ${REPO_ROOT}/src/activities/reader/ReaderGrayPass.cpp
  )
  target_include_directories(${target} BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${REPO_ROOT}/test/common/logging
    ${REPO_ROOT}/src/activities/reader
    ${REPO_ROOT}/lib/hal
  )
  target_link_libraries(${target} PRIVATE crosspoint_test_common GTest::gtest_main)
  if(variant STREQUAL "Psram")
    target_compile_definitions(${target} PRIVATE BOARD_HAS_PSRAM)
  endif()
  gtest_discover_tests(${target} TEST_PREFIX ${variant}.)
endforeach()
