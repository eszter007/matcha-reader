#pragma once

// Host stand-in for lib/hal/HalDisplay.h: a framebuffer and no panel.

#include <Arduino.h>

#include <cstdint>
#include <cstring>
#include <vector>

// A test build sets the scale of the UI. 1.0: drawn at the size asked for.
#ifndef TEST_UI_SCALE
#define TEST_UI_SCALE 1.0f
#endif
#ifndef CROSSPOINT_GRAY_UI
#define CROSSPOINT_GRAY_UI 0
#endif
#ifndef CROSSPOINT_HIRES_UI_ICONS
#define CROSSPOINT_HIRES_UI_ICONS 0
#endif

class HalDisplay {
 public:
  static constexpr float UI_SCALE = TEST_UI_SCALE;
  enum RefreshMode { FULL_REFRESH, HALF_REFRESH, FAST_REFRESH };
  enum class GrayscaleMode : uint8_t { Overlay, Absolute };
  enum class GrayscaleBase : uint8_t { Fast };
  struct GrayscaleCapabilities {
    bool asyncBase = false;
    bool stripUploads = false;
  };

  static constexpr uint16_t DISPLAY_WIDTH = 800;
  static constexpr uint16_t DISPLAY_HEIGHT = 480;
  static constexpr uint16_t DISPLAY_WIDTH_BYTES = DISPLAY_WIDTH / 8;
  static constexpr uint32_t BUFFER_SIZE = DISPLAY_WIDTH_BYTES * DISPLAY_HEIGHT;

  uint8_t* getFrameBuffer() { return frame.data(); }
  uint16_t getDisplayWidth() const { return DISPLAY_WIDTH; }
  uint16_t getDisplayHeight() const { return DISPLAY_HEIGHT; }
  uint16_t getDisplayWidthBytes() const { return DISPLAY_WIDTH_BYTES; }
  uint32_t getBufferSize() const { return BUFFER_SIZE; }
  void clearScreen(const uint8_t color) { memset(frame.data(), color, frame.size()); }
  uint8_t* lendFrameBufferStorage(uint32_t*) { return nullptr; }
  void returnFrameBufferStorage() {}
  bool isInverted() const { return false; }

  void displayBuffer(RefreshMode, bool) {}
  void displayBufferAsync(RefreshMode) {}
  void displayWindow(int, int, int, int, bool) {}
  void drawImage(const uint8_t*, int, int, int, int) {}
  void waitRefreshComplete() {}
  bool supportsAsyncRefresh() const { return false; }
  GrayscaleCapabilities grayscaleCapabilities(GrayscaleMode) const { return {}; }
  void displayGrayscaleBase(RefreshMode, bool) {}
  bool displayGrayscaleBase(GrayscaleMode, RefreshMode, bool) { return false; }
  bool displayRetainedGrayscaleOverlay(int, int, int, int, bool) { return false; }
  void preconditionGrayscale() {}
  void copyGrayscaleLsbBuffers(const uint8_t*) {}
  void copyGrayscaleMsbBuffers(const uint8_t*) {}
  void displayGrayBuffer(bool) {}
  void cleanupGrayscaleBuffers(const uint8_t*) {}
  void writeGrayscalePlaneStrip(bool, const uint8_t*, uint16_t, uint16_t) {}

 private:
  std::vector<uint8_t> frame = std::vector<uint8_t>(BUFFER_SIZE, 0xFF);
};
