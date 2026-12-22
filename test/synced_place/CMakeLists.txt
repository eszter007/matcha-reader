add_executable(SyncedPlaceTest
  SyncedPlaceTest.cpp
  ${REPO_ROOT}/src/activities/reader/SyncedPlace.cpp
  ${REPO_ROOT}/lib/FsHelpers/StagedFile.cpp
)
# The stubs come first: they replace the book, the position mapper and the render lock.
target_include_directories(SyncedPlaceTest BEFORE PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/src/activities/reader
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/KOReaderSync
  ${REPO_ROOT}/src
)
target_link_libraries(SyncedPlaceTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(SyncedPlaceTest)
