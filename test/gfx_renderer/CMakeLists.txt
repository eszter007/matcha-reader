# The real GfxRenderer.cpp over a framebuffer in memory. Built as for an ESP32-S3 with PSRAM, which has every
# drawing path: the one-pass gray planes and the packed image rows.
file(GLOB IMAGE_OPS_SOURCES ${REPO_ROOT}/lib/ImageOps/src/*.cpp)
add_executable(GfxRendererTest
  GfxRendererTest.cpp
  FontCacheManagerStub.cpp
  ${REPO_ROOT}/lib/GfxRenderer/GfxRenderer.cpp
  ${REPO_ROOT}/lib/GfxRenderer/Bitmap.cpp
  ${REPO_ROOT}/lib/GfxRenderer/BitmapHelpers.cpp
  ${REPO_ROOT}/lib/GfxRenderer/ImagePackedWriter.cpp
  ${REPO_ROOT}/lib/EpdFont/EpdFont.cpp
  ${REPO_ROOT}/lib/EpdFont/EpdFontFamily.cpp
  ${IMAGE_OPS_SOURCES}
  ${REPO_ROOT}/lib/Memory/BuildScratch.cpp
  ${REPO_ROOT}/lib/MiniBidi/BidiUtils.cpp
  ${REPO_ROOT}/lib/MiniBidi/minibidi.c
  ${REPO_ROOT}/lib/Utf8/IndicReorder.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
target_include_directories(GfxRendererTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/common/hal_memory
  ${REPO_ROOT}/test/common/hal_storage
  ${REPO_ROOT}/test/common/logging
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Epub/Epub/converters
  ${REPO_ROOT}/lib/GfxRenderer
  ${REPO_ROOT}/lib/ImageOps/include
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/MiniBidi
  ${REPO_ROOT}/lib/Utf8
)
target_compile_definitions(GfxRendererTest PRIVATE BOARD_HAS_PSRAM CROSSPOINT_ACCELERATED_IMAGES=1)
target_link_libraries(GfxRendererTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(GfxRendererTest)

# The same renderer at the UI scale of the Metalio E-Ink4-Plus.
get_target_property(GFX_SOURCES GfxRendererTest SOURCES)
list(TRANSFORM GFX_SOURCES REPLACE "^GfxRendererTest.cpp$" "GfxRendererScaledTest.cpp")
add_executable(GfxRendererScaledTest ${GFX_SOURCES})
get_target_property(GFX_INCLUDES GfxRendererTest INCLUDE_DIRECTORIES)
target_include_directories(GfxRendererScaledTest PRIVATE ${GFX_INCLUDES})
target_compile_definitions(GfxRendererScaledTest PRIVATE BOARD_HAS_PSRAM CROSSPOINT_ACCELERATED_IMAGES=1 TEST_UI_SCALE=1.5f CROSSPOINT_UI_SCALE=1)
target_link_libraries(GfxRendererScaledTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(GfxRendererScaledTest)
