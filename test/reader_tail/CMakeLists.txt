# What the reader does behind a page that is on screen: loading the neighbours' glyphs and pictures,
# and laying out the next chapter. The stubs come first: they replace the book, the fonts and the heap.
set(NextChapterBuildSources ${REPO_ROOT}/src/activities/reader/ReaderGlyphWarm.cpp)
foreach(name ReaderGlyphWarm ReaderImageWarm NextChapterBuild)
  add_executable(${name}Test
    ${name}Test.cpp
    ${REPO_ROOT}/src/activities/reader/${name}.cpp
    ${REPO_ROOT}/src/activities/reader/RenderYield.cpp
    ${${name}Sources}
  )
  target_include_directories(${name}Test BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${REPO_ROOT}/test/common/logging
    ${REPO_ROOT}/src/activities/reader
  )
  target_link_libraries(${name}Test PRIVATE crosspoint_test_common GTest::gtest_main)
  gtest_discover_tests(${name}Test)
endforeach()
