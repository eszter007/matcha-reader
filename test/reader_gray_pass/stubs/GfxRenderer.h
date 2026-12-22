#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "HalDisplay.h"

// Writes down every call, as "B" for the B/W mode, "L" and "M" for the planes and one word for the rest.
class GfxRenderer {
 public:
  enum RenderMode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB };
  static constexpr int HEIGHT = 400;
  static constexpr int WIDTH_BYTES = 10;

  int getDisplayHeight() const { return HEIGHT; }
  int getDisplayWidthBytes() const { return WIDTH_BYTES; }
  bool panelHasGrayPlanes() const { return grayPlanes; }
  // "half" or "fast", with "~" when the caller does not wait for it.
  void displayBuffer(const HalDisplay::RefreshMode mode) const { add(nameOf(mode)); }
  void displayBufferAsync(const HalDisplay::RefreshMode mode) const { add("~" + nameOf(mode)); }
  bool displayGrayscaleBase(HalDisplay::GrayscaleMode, const HalDisplay::RefreshMode mode) const {
    add("base-" + nameOf(mode));
    return absoluteStarts;
  }
  struct Capabilities {
    bool grays = true;
    bool supported() const { return grays; }
  };
  Capabilities grayscaleCapabilities() const { return {grays}; }
  void waitRefreshComplete() const { add("wait"); }
  void setRenderMode(const RenderMode mode) { add(mode == BW ? "B" : mode == GRAYSCALE_LSB ? "L" : "M"); }
  void displayGrayBuffer() const { add("gray"); }
  void cleanupGrayscaleWithFrameBuffer() const { add("resync"); }
  bool storeBwBuffer() {
    add("park");
    return parks;
  }
  void restoreBwBuffer() { add("unpark"); }
  void clearScreen(const uint8_t color) const { lastClear = color; }
  void beginStripTarget(uint8_t*, const int y, const int rows) {
    add("band" + std::to_string(y) + "+" + std::to_string(rows));
  }
  void beginGrayPairTarget(uint8_t*, uint8_t*, const int rows) { add("pair" + std::to_string(rows)); }
  void endStripTarget() const {}
  void writeGrayscalePlaneStrip(const bool lsb, const uint8_t*, const int y, const int rows) const {
    add(std::string(lsb ? "upL" : "upM") + std::to_string(y) + "+" + std::to_string(rows));
  }
  void copyGrayscaleLsbBuffers() const { add("copyL"); }
  void copyGrayscaleMsbBuffers() const { add("copyM"); }

  void add(const std::string& what) const { calls += (calls.empty() ? "" : " ") + what; }

  mutable std::string calls;
  mutable int lastClear = -1;
  bool parks = true;
  bool grayPlanes = false;
  bool absoluteStarts = true;
  bool grays = true;

 private:
  static std::string nameOf(const HalDisplay::RefreshMode mode) {
    return mode == HalDisplay::HALF_REFRESH ? "half" : "fast";
  }
};
