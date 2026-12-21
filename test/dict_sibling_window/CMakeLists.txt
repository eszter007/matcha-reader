add_executable(DictSiblingWindowTest
  DictSiblingWindowTest.cpp
  ${REPO_ROOT}/lib/Dict/DictIndex.cpp
  ${REPO_ROOT}/lib/Memory/ResidentFiles.cpp
  ${REPO_ROOT}/lib/Memory/BlockCache.cpp
)

# The host stand-ins come first so <HalStorage.h> and <Logging.h> resolve to them rather than the
# firmware headers.
target_include_directories(DictSiblingWindowTest BEFORE PRIVATE
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/test/common/dict
  ${REPO_ROOT}/test/common/hal_storage
  ${REPO_ROOT}/test/common/hal_memory
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/lib/Dict
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/hal
)

target_link_libraries(DictSiblingWindowTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(DictSiblingWindowTest)
