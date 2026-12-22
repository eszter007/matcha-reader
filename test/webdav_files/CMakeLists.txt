add_executable(WebDAVFilesTest
  WebDAVFilesTest.cpp
  ${REPO_ROOT}/src/network/WebDAVFiles.cpp
  ${REPO_ROOT}/src/util/BookWalk.cpp
  ${REPO_ROOT}/src/util/BookmarkUtil.cpp
  ${REPO_ROOT}/src/util/MangaBookmarks.cpp
  ${REPO_ROOT}/src/util/RenameWithState.cpp
  ${REPO_ROOT}/lib/EpdFont/SdCardFontRegistry.cpp
  ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
# The in-memory HalStorage of the library builder tests, with the book state stubs of the book walk tests.
target_include_directories(WebDAVFilesTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/book_walk/stubs
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/test/fs_helpers/stubs
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/LibraryIndex
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/src
  ${REPO_ROOT}/test/sync_extensions/stubs  # mbedtls/sha256.h
)
target_link_libraries(WebDAVFilesTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(WebDAVFilesTest)
