#pragma once

#include <HalStorage.h>

#include <cstdint>
#include <memory>
#include <string>

#include "BitmapHelpers.h"

enum class BmpReaderError : uint8_t {
  Ok = 0,
  FileInvalid,
  SeekStartFailed,

  NotBMP,
  DIBTooSmall,

  BadPlanes,
  UnsupportedBpp,
  UnsupportedCompression,

  BadDimensions,
  ImageTooLarge,
  PaletteTooLarge,

  SeekPixelDataFailed,
  BufferTooSmall,
  OomRowBuffer,
  ShortReadRow,
  OomDitherer,
};

class Bitmap {
 public:
  static const char* errorToString(BmpReaderError err);

  // baseOffset: where the bitmap starts in the file (a second bitmap stored
  // after the first one's pixel data starts at that one's dataEnd()).
  explicit Bitmap(HalFile& file, bool dithering = false, bool originalThresholds = false, uint32_t baseOffset = 0)
      : file(&file), dithering(dithering), originalThresholds(originalThresholds), baseOffset(baseOffset) {}
  // A whole BMP file already in memory (the cover cache). `data` must outlive the Bitmap.
  Bitmap(const uint8_t* data, size_t size, bool dithering = false, bool originalThresholds = false)
      : mem(data), memSize(size), dithering(dithering), originalThresholds(originalThresholds) {}
  ~Bitmap();
  BmpReaderError parseHeaders();
  BmpReaderError readNextRow(uint8_t* data, uint8_t* rowBuffer) const;
  BmpReaderError rewindToData() const;
  // Read the whole pixel array into RAM with ONE SD transaction so readNextRow() becomes a
  // memcpy. Every SD read pays a fixed mutex+transaction cost, so row-by-row reading of a
  // 226-row cover thumb costs ~226 transactions (~100ms) for ~10KB of data. Call after
  // parseHeaders() and BEFORE the first readNextRow() (it rewinds to the start of pixel data).
  // A false return (image above the size cap, or no heap) is not an error -- readNextRow()
  // just keeps reading row-wise from the file.
  bool preload() const;
  // Unprocessed luminance of display-order row y (0 = top); leaves readNextRow()'s dither state alone.
  BmpReaderError readRowGray(int y, uint8_t* gray, uint8_t* rowBuffer) const;
  int getWidth() const { return width; }
  int getHeight() const { return height; }
  bool isTopDown() const { return topDown; }
  bool hasGreyscale() const { return bpp > 1; }
  int getRowBytes() const { return rowBytes; }
  bool is1Bit() const { return bpp == 1; }
  uint16_t getBpp() const { return bpp; }
  // Map every pixel to the nearest of the four levels by luminance (the native-palette path)
  // instead of the photo thresholds, which turn light grays white. For line art such as a logo.
  void setEvenLevels(const bool enabled) { evenLevels = enabled; }
  // Composite a 32-bit BMP that declares an alpha mask over white. Files without one keep their
  // alpha byte unread: BI_RGB writers often leave it 0 meaning "unused".
  void setTransparentAsWhite(const bool enabled) { transparentAsWhite = enabled; }
  // Advance past the next row without decoding it (a seek, not a read).
  BmpReaderError skipRow() const;
  // The file the bitmap is read from, null for one in memory.
  HalFile* source() const { return file; }
  // File offset just past the pixel data.
  uint32_t dataEnd() const { return bfOffBits + static_cast<uint32_t>(rowBytes) * static_cast<uint32_t>(height); }
  // True when the bitmap at `path` is damaged, or when it is a 1- or 2-bit one
  // with no complete 8-bit gray copy of the same size after its pixel data and
  // no "<path>.nogray" marker beside it.
  static bool lacksGrayCopy(const std::string& path);
  bool hasNativePalette() const { return nativePalette; }

 private:
  uint16_t readLE16() const;
  uint32_t readLE32() const;
  // Source access: the file, or the in-memory copy when mem is set.
  bool srcSeek(size_t pos) const;
  bool srcSkip(size_t count) const;
  int srcRead(void* buf, size_t count) const;

  HalFile* file = nullptr;
  const uint8_t* mem = nullptr;
  size_t memSize = 0;
  mutable size_t memPos = 0;
  bool dithering = false;
  bool originalThresholds = false;
  uint32_t baseOffset = 0;
  int width = 0;
  int height = 0;
  bool topDown = false;
  uint32_t bfOffBits = 0;
  uint16_t bpp = 0;
  uint32_t colorsUsed = 0;
  bool nativePalette = false;  // true if all palette entries map to native gray levels
  bool evenLevels = false;
  bool transparentAsWhite = false;
  bool hasAlpha = false;  // 32-bit with an 0xFF000000 alpha mask in a V3+ header
  int rowBytes = 0;
  uint8_t paletteLum[256] = {};

  // Preloaded pixel array (see preload()); mutable because the draw paths take const Bitmap&.
  mutable std::unique_ptr<uint8_t[]> preloadBuf;
  mutable size_t preloadPos = 0;

  // Dithering state (mutable for const methods)
  mutable int16_t* errorCurRow = nullptr;
  mutable int16_t* errorNextRow = nullptr;
  mutable int prevRowY = -1;  // Track row progression for error propagation

  mutable AtkinsonDitherer* atkinsonDitherer = nullptr;
  mutable FloydSteinbergDitherer* fsDitherer = nullptr;
};
