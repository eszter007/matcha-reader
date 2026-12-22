add_executable(BookWalkTest
  BookWalkTest.cpp
  ${REPO_ROOT}/src/util/BookWalk.cpp
  ${REPO_ROOT}/src/util/BookmarkUtil.cpp
  ${REPO_ROOT}/src/util/MangaBookmarks.cpp
  ${REPO_ROOT}/src/util/RemoteProgress.cpp
  ${REPO_ROOT}/src/util/RenameWithState.cpp
  ${REPO_ROOT}/lib/FsHelpers/StagedFile.cpp
  ${REPO_ROOT}/src/util/SyncedPosition.cpp
  ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
target_include_directories(BookWalkTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/test/fs_helpers/stubs
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/LibraryIndex
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/src
  ${REPO_ROOT}/test/sync_extensions/stubs  # mbedtls/sha256.h
)
target_link_libraries(BookWalkTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(BookWalkTest)
