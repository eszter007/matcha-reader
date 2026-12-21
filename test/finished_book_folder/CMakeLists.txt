add_executable(FinishedBookFolderTest
  FinishedBookFolderTest.cpp
  ${REPO_ROOT}/src/ClippingStore.cpp
  ${REPO_ROOT}/src/util/FinishedBookFolder.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
# The stubs come first: they replace the stores that hold a book's path.
target_include_directories(FinishedBookFolderTest BEFORE PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/clipping_store/stubs
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/lib/Utf8
)
target_link_libraries(FinishedBookFolderTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(FinishedBookFolderTest)
