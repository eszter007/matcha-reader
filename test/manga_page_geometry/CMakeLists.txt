add_executable(MangaPageGeometryTest
  MangaPageGeometryTest.cpp
  ${REPO_ROOT}/src/activities/reader/MangaPageGeometry.cpp
)
target_include_directories(MangaPageGeometryTest PRIVATE ${REPO_ROOT}/src/activities/reader)
target_link_libraries(MangaPageGeometryTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(MangaPageGeometryTest)
