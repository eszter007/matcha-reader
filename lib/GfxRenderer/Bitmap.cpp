#include "Bitmap.h"

#include <ImageOpsConfig.h>
#include <Logging.h>

#if CROSSPOINT_ACCELERATED_IMAGES
#include <ImageOps.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>

// ============================================================================
// IMAGE PROCESSING OPTIONS
// ============================================================================
// Dithering is applied when converting high-color BMPs to the display's native
// 2-bit (4-level) grayscale. Images whose palette entries all map to native
// gray levels (0, 85, 170, 255 ±21) are mapped directly without dithering.
// For cover images, dithering is done in JpegToBmpConverter.cpp instead.
constexpr bool USE_ATKINSON = true;  // Use Atkinson dithering instead of Floyd-Steinberg
// ============================================================================

Bitmap::~Bitmap() {
  delete[] errorCurRow;
  delete[] errorNextRow;

  delete atkinsonDitherer;
  delete fsDitherer;
}

bool Bitmap::srcSeek(const size_t pos) const {
  if (mem) {
    if (pos > memSize) return false;
    memPos = pos;
    return true;
  }
  return file->seek(pos);
}

bool Bitmap::srcSkip(const size_t count) const {
  if (mem) return srcSeek(memPos + count);
  return file->seekCur(static_cast<int64_t>(count));
}

int Bitmap::srcRead(void* buf, const size_t count) const {
  if (mem) {
    const size_t n = std::min(count, memSize - memPos);
    memcpy(buf, mem + memPos, n);
    memPos += n;
    return static_cast<int>(n);
  }
  return file->read(buf, count);
}

uint16_t Bitmap::readLE16() const {
  uint8_t b[2] = {};
  srcRead(b, sizeof(b));
  return static_cast<uint16_t>(b[0]) | (static_cast<uint16_t>(b[1]) << 8);
}

uint32_t Bitmap::readLE32() const {
  uint8_t b[4] = {};
  srcRead(b, sizeof(b));
  return static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) | (static_cast<uint32_t>(b[2]) << 16) |
         (static_cast<uint32_t>(b[3]) << 24);
}

const char* Bitmap::errorToString(BmpReaderError err) {
  switch (err) {
    case BmpReaderError::Ok:
      return "Ok";
    case BmpReaderError::FileInvalid:
      return "FileInvalid";
    case BmpReaderError::SeekStartFailed:
      return "SeekStartFailed";
    case BmpReaderError::NotBMP:
      return "NotBMP (missing 'BM')";
    case BmpReaderError::DIBTooSmall:
      return "DIBTooSmall (<40 bytes)";
    case BmpReaderError::BadPlanes:
      return "BadPlanes (!= 1)";
    case BmpReaderError::UnsupportedBpp:
      return "UnsupportedBpp (expected 1, 2, 4, 8, 24, or 32)";
    case BmpReaderError::UnsupportedCompression:
      return "UnsupportedCompression (expected BI_RGB or BI_BITFIELDS for 32bpp)";
    case BmpReaderError::BadDimensions:
      return "BadDimensions";
    case BmpReaderError::ImageTooLarge:
      return "ImageTooLarge (max 2048x3072)";
    case BmpReaderError::PaletteTooLarge:
      return "PaletteTooLarge";

    case BmpReaderError::SeekPixelDataFailed:
      return "SeekPixelDataFailed";
    case BmpReaderError::BufferTooSmall:
      return "BufferTooSmall";

    case BmpReaderError::OomRowBuffer:
      return "OomRowBuffer";
    case BmpReaderError::OomDitherer:
      return "OomDitherer";
    case BmpReaderError::ShortReadRow:
      return "ShortReadRow";
  }
  return "Unknown";
}

BmpReaderError Bitmap::parseHeaders() {
  // A Bitmap outlives the file it last read: the home cover cache keeps one instance and reopens
  // its single HalFile for each cover. Without this, preload() sees a live buffer, hands back the
  // previous image's pixels with the read position at its end, and every cover after the first
  // fails at row 0.
  preloadBuf.reset();
  preloadPos = 0;
  prevRowY = -1;
  // Any ditherer left from a previous file must go before this parse decides
  // anything: the read path keys off the raw pointers, and a row buffer sized
  // for the old width would overflow on this one.
  delete atkinsonDitherer;
  atkinsonDitherer = nullptr;
  delete fsDitherer;
  fsDitherer = nullptr;
  if (!mem && (!file || !*file)) return BmpReaderError::FileInvalid;
  if (!srcSeek(baseOffset)) return BmpReaderError::SeekStartFailed;

  // --- BMP FILE HEADER ---
  const uint16_t bfType = readLE16();
  if (bfType != 0x4D42) return BmpReaderError::NotBMP;

  srcSkip(8);
  bfOffBits = readLE32() + baseOffset;  // absolute, so every later seek lands in this bitmap

  // --- DIB HEADER ---
  const uint32_t biSize = readLE32();
  if (biSize < 40) return BmpReaderError::DIBTooSmall;

  width = static_cast<int32_t>(readLE32());
  const auto rawHeight = static_cast<int32_t>(readLE32());
  topDown = rawHeight < 0;
  height = topDown ? -rawHeight : rawHeight;

  const uint16_t planes = readLE16();
  bpp = readLE16();
  const uint32_t comp = readLE32();
  const bool validBpp = bpp == 1 || bpp == 2 || bpp == 4 || bpp == 8 || bpp == 24 || bpp == 32;

  if (planes != 1) return BmpReaderError::BadPlanes;
  if (!validBpp) return BmpReaderError::UnsupportedBpp;
  // Allow BI_RGB (0) for all, and BI_BITFIELDS (3) for 32bpp which is common for BGRA masks.
  if (!(comp == 0 || (bpp == 32 && comp == 3))) return BmpReaderError::UnsupportedCompression;

  srcSkip(12);  // biSizeImage, biXPelsPerMeter, biYPelsPerMeter
  colorsUsed = readLE32();
  // BMP spec: colorsUsed==0 means default (2^bpp for paletted formats)
  if (colorsUsed == 0 && bpp <= 8) colorsUsed = 1u << bpp;
  if (colorsUsed > 256u) return BmpReaderError::PaletteTooLarge;
  srcSkip(4);  // biClrImportant
  hasAlpha = false;
  if (bpp == 32 && biSize >= 56) {
    srcSkip(12);  // red, green and blue masks
    hasAlpha = readLE32() == 0xFF000000u;
  }

  if (width <= 0 || height <= 0) return BmpReaderError::BadDimensions;

  // Safety limits to prevent memory issues on ESP32
  constexpr int MAX_IMAGE_WIDTH = 2048;
  constexpr int MAX_IMAGE_HEIGHT = 3072;
  if (width > MAX_IMAGE_WIDTH || height > MAX_IMAGE_HEIGHT) {
    return BmpReaderError::ImageTooLarge;
  }

  // Pre-calculate Row Bytes to avoid doing this every row
  rowBytes = (width * bpp + 31) / 32 * 4;

  for (int i = 0; i < 256; i++) paletteLum[i] = static_cast<uint8_t>(i);
  // The palette follows the DIB header, which is longer than 40 bytes for V4/V5 files.
  if (colorsUsed > 0 && !srcSeek(baseOffset + 14 + biSize)) return BmpReaderError::SeekPixelDataFailed;
  if (colorsUsed > 0) {
    for (uint32_t i = 0; i < colorsUsed; i++) {
      uint8_t rgb[4];
      srcRead(rgb, 4);  // Read B, G, R, Reserved in one go
      paletteLum[i] = (77u * rgb[2] + 150u * rgb[1] + 29u * rgb[0]) >> 8;
    }
  }

  if (!srcSeek(bfOffBits)) {
    return BmpReaderError::SeekPixelDataFailed;
  }

  // Check if palette luminances map cleanly to the display's 4 native gray levels.
  // Native levels are 0, 85, 170, 255 — i.e. values where (lum >> 6) is lossless.
  // If all palette entries are near a native level, we can skip dithering entirely.
  nativePalette = bpp <= 2;  // 1-bit and 2-bit are always native
  if (!nativePalette && bpp <= 8 && colorsUsed > 0) {
    nativePalette = true;
    for (uint32_t i = 0; i < colorsUsed; i++) {
      const uint8_t lum = paletteLum[i];
      const uint8_t level = lum >> 6;            // quantize to 0-3
      const uint8_t reconstructed = level * 85;  // back to 0, 85, 170, 255
      if (lum > reconstructed + 21 || lum + 21 < reconstructed) {
        nativePalette = false;  // luminance is too far from any native level
        break;
      }
    }
  }

  // Decide pixel processing strategy:
  //  - Native palette → direct mapping, no processing needed
  //  - High-color + dithering enabled → error-diffusion dithering (Atkinson or Floyd-Steinberg)
  //  - High-color + dithering disabled → simple quantization (no error diffusion)
  const bool highColor = !nativePalette;
  if (highColor && dithering) {
    // nothrow object + isValid() guard on its internal row buffers: an OOM here (a large high-color
    // BMP on a tight heap) fails the parse instead of aborting the firmware under -fno-exceptions.
    if (USE_ATKINSON) {
      atkinsonDitherer = new (std::nothrow) AtkinsonDitherer(width, originalThresholds);
      if (!atkinsonDitherer || !atkinsonDitherer->isValid()) {
        delete atkinsonDitherer;
        atkinsonDitherer = nullptr;
        LOG_ERR("BMP", "OOM: Atkinson ditherer or row buffers");
        return BmpReaderError::OomDitherer;
      }
    } else {
      fsDitherer = new (std::nothrow) FloydSteinbergDitherer(width, originalThresholds);
      if (!fsDitherer || !fsDitherer->isValid()) {
        delete fsDitherer;
        fsDitherer = nullptr;
        LOG_ERR("BMP", "OOM: Floyd-Steinberg ditherer or row buffers");
        return BmpReaderError::OomDitherer;
      }
    }
  }

  return BmpReaderError::Ok;
}

bool Bitmap::preload() const {
  if (preloadBuf || mem) return true;  // memory reads are already one copy per row
  // Cap: a full-screen 1-bit BMP is 48KB; anything larger stays row-wise rather than demanding
  // a big contiguous block from a possibly-tight heap.
  constexpr size_t PRELOAD_MAX_BYTES = 48 * 1024;
  const size_t total = static_cast<size_t>(rowBytes) * static_cast<size_t>(height);
  if (total == 0 || total > PRELOAD_MAX_BYTES) return false;
  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[total]);
  if (!buf) return false;  // not an error: reader falls back to row-wise file reads
  if (!srcSeek(bfOffBits)) return false;
  if (srcRead(buf.get(), total) != static_cast<int>(total)) return false;
  preloadBuf = std::move(buf);
  preloadPos = 0;
  return true;
}

// packed 2bpp output, 0 = black, 1 = dark gray, 2 = light gray, 3 = white
BmpReaderError Bitmap::skipRow() const {
  if (preloadBuf) {
    if (preloadPos + static_cast<size_t>(rowBytes) > static_cast<size_t>(rowBytes) * height) {
      return BmpReaderError::ShortReadRow;
    }
    preloadPos += rowBytes;
  } else if (!srcSkip(rowBytes)) {
    return BmpReaderError::ShortReadRow;
  }
  prevRowY += 1;
  return BmpReaderError::Ok;
}

BmpReaderError Bitmap::readNextRow(uint8_t* data, uint8_t* rowBuffer) const {
  // Note: rowBuffer should be pre-allocated by the caller to size 'rowBytes'
  if (preloadBuf) {
    if (preloadPos + static_cast<size_t>(rowBytes) > static_cast<size_t>(rowBytes) * height) {
      return BmpReaderError::ShortReadRow;
    }
    memcpy(rowBuffer, preloadBuf.get() + preloadPos, rowBytes);
    preloadPos += rowBytes;
  } else if (srcRead(rowBuffer, rowBytes) != rowBytes) {
    return BmpReaderError::ShortReadRow;
  }

  prevRowY += 1;

  uint8_t* outPtr = data;
  uint8_t currentOutByte = 0;
  int bitShift = 6;
  int currentX = 0;

  // Helper lambda to pack 2bpp color into the output stream
  auto packPixel = [&](const uint8_t lum) {
    uint8_t color;
    if (atkinsonDitherer) {
      color = atkinsonDitherer->processPixel(adjustPixel(lum), currentX);
    } else if (fsDitherer) {
      color = fsDitherer->processPixel(adjustPixel(lum), currentX);
    } else {
      if (nativePalette || evenLevels) {
        // Palette matches native gray levels: direct mapping (still apply brightness/contrast/gamma)
        color = static_cast<uint8_t>(adjustPixel(lum) >> 6);
      } else {
        // Non-native palette with dithering disabled: simple quantization
        color = quantize(adjustPixel(lum), currentX, prevRowY);
      }
    }
    currentOutByte |= (color << bitShift);
    if (bitShift == 0) {
      *outPtr++ = currentOutByte;
      currentOutByte = 0;
      bitShift = 6;
    } else {
      bitShift -= 2;
    }
    currentX++;
  };

#if CROSSPOINT_ACCELERATED_IMAGES
  const auto packDecodedRow = [&]() {
    // One full 1-bit SIMD block; BGR24 reuses the same bounded scratch.
    constexpr int CHUNK_PIXELS = 128;
    alignas(16) uint8_t pixels[CHUNK_PIXELS];
    for (int first = 0; first < width; first += CHUNK_PIXELS) {
      const int count = std::min(CHUNK_PIXELS, width - first);
      if (bpp == 24) {
        imageops::bgr24ToGraySpan(rowBuffer + first * 3, pixels, count);
        for (int i = 0; i < count; ++i) packPixel(pixels[i]);
      } else {
        imageops::unpackIndexSpan(rowBuffer, pixels, count, static_cast<imageops::IndexDepth>(bpp), first);
        for (int i = 0; i < count; ++i) packPixel(paletteLum[pixels[i]]);
      }
    }
  };
#endif

  uint8_t lum;

  switch (bpp) {
    case 32: {
      const uint8_t* p = rowBuffer;
      const bool overWhite = transparentAsWhite && hasAlpha;
      for (int x = 0; x < width; x++) {
        lum = (77u * p[2] + 150u * p[1] + 29u * p[0]) >> 8;
        if (overWhite) lum = static_cast<uint8_t>((lum * p[3] + 255u * (255u - p[3])) / 255u);
        packPixel(lum);
        p += 4;
      }
      break;
    }
    case 24: {
#if CROSSPOINT_ACCELERATED_IMAGES
      packDecodedRow();
#else
      const uint8_t* p = rowBuffer;
      for (int x = 0; x < width; x++) {
        lum = (77u * p[2] + 150u * p[1] + 29u * p[0]) >> 8;
        packPixel(lum);
        p += 3;
      }
#endif
      break;
    }
    case 8: {
      for (int x = 0; x < width; x++) {
        packPixel(paletteLum[rowBuffer[x]]);
      }
      break;
    }
    case 4: {
#if CROSSPOINT_ACCELERATED_IMAGES
      packDecodedRow();
#else
      for (int x = 0; x < width; x++) {
        const uint8_t nibble = (x & 1) ? (rowBuffer[x >> 1] & 0x0F) : (rowBuffer[x >> 1] >> 4);
        packPixel(paletteLum[nibble]);
      }
#endif
      break;
    }
    case 2: {
#if CROSSPOINT_ACCELERATED_IMAGES
      if (nativePalette && !atkinsonDitherer && !fsDitherer) {
        bool identity = true;
        for (int i = 0; i < 4; ++i) {
          if ((adjustPixel(paletteLum[i]) >> 6) != i) identity = false;
        }
        if (identity) {
          const int bytes = (width + 3) / 4;
          memcpy(data, rowBuffer, bytes);
          if (width & 3) data[bytes - 1] &= static_cast<uint8_t>(0xffu << (8 - (width & 3) * 2));
          break;
        }
      }
      packDecodedRow();
#else
      for (int x = 0; x < width; x++) {
        lum = paletteLum[(rowBuffer[x >> 2] >> (6 - ((x & 3) * 2))) & 0x03];
        packPixel(lum);
      }
#endif
      break;
    }
    case 1: {
#if CROSSPOINT_ACCELERATED_IMAGES
      if (nativePalette && !atkinsonDitherer && !fsDitherer) {
        // Spread four source bits into the low bit of four 2bpp lanes.
        static constexpr uint8_t SPREAD[16] = {0, 1, 4, 5, 16, 17, 20, 21, 64, 65, 68, 69, 80, 81, 84, 85};
        const unsigned zero = adjustPixel(paletteLum[0]) >> 6;
        const unsigned one = adjustPixel(paletteLum[1]) >> 6;
        for (int x = 0; x < width; x += 4) {
          const uint8_t packed = rowBuffer[x >> 3];
          const uint8_t nibble = (x & 4) ? packed & 0x0f : packed >> 4;
          const uint8_t lanes = SPREAD[nibble];
          data[x >> 2] = static_cast<uint8_t>(lanes * one | (lanes ^ 0x55u) * zero);
        }
        if (width & 3) data[(width - 1) / 4] &= static_cast<uint8_t>(0xffu << (8 - (width & 3) * 2));
        break;
      }
      packDecodedRow();
#else
      for (int x = 0; x < width; x++) {
        // Get palette index (0 or 1) from bit at position x
        const uint8_t palIndex = (rowBuffer[x >> 3] & (0x80 >> (x & 7))) ? 1 : 0;
        // Use palette lookup for proper black/white mapping
        lum = paletteLum[palIndex];
        packPixel(lum);
      }
#endif
      break;
    }
    default:
      return BmpReaderError::UnsupportedBpp;
  }

  if (atkinsonDitherer)
    atkinsonDitherer->nextRow();
  else if (fsDitherer)
    fsDitherer->nextRow();

  // Flush remaining bits if width is not a multiple of 4
  if (bitShift != 6) *outPtr = currentOutByte;

  return BmpReaderError::Ok;
}

BmpReaderError Bitmap::readRowGray(const int y, uint8_t* gray, uint8_t* rowBuffer) const {
  const uint32_t fileRow = topDown ? y : height - 1 - y;
  if (!srcSeek(bfOffBits + fileRow * rowBytes)) return BmpReaderError::SeekPixelDataFailed;
  if (srcRead(rowBuffer, rowBytes) != rowBytes) return BmpReaderError::ShortReadRow;

  switch (bpp) {
    case 32:
    case 24: {
#if CROSSPOINT_ACCELERATED_IMAGES
      if (bpp == 24) {
        imageops::bgr24ToGraySpan(rowBuffer, gray, width);
        break;
      }
#endif
      const int step = bpp / 8;
      const uint8_t* p = rowBuffer;
      for (int x = 0; x < width; x++, p += step) gray[x] = (77u * p[2] + 150u * p[1] + 29u * p[0]) >> 8;
      break;
    }
    case 8:
      for (int x = 0; x < width; x++) gray[x] = paletteLum[rowBuffer[x]];
      break;
#if CROSSPOINT_ACCELERATED_IMAGES
    case 4:
    case 2:
    case 1:
      imageops::unpackIndexSpan(rowBuffer, gray, width, static_cast<imageops::IndexDepth>(bpp));
      for (int x = 0; x < width; x++) gray[x] = paletteLum[gray[x]];
      break;
#else
    case 4:
      for (int x = 0; x < width; x++)
        gray[x] = paletteLum[(x & 1) ? (rowBuffer[x >> 1] & 0x0F) : (rowBuffer[x >> 1] >> 4)];
      break;
    case 2:
      for (int x = 0; x < width; x++) gray[x] = paletteLum[(rowBuffer[x >> 2] >> (6 - ((x & 3) * 2))) & 0x03];
      break;
    case 1:
      for (int x = 0; x < width; x++) gray[x] = paletteLum[(rowBuffer[x >> 3] & (0x80 >> (x & 7))) ? 1 : 0];
      break;
#endif
    default:
      return BmpReaderError::UnsupportedBpp;
  }
  return BmpReaderError::Ok;
}

BmpReaderError Bitmap::rewindToData() const {
  if (preloadBuf) {
    preloadPos = 0;
  } else if (!srcSeek(bfOffBits)) {
    return BmpReaderError::SeekPixelDataFailed;
  }

  // Reset dithering when rewinding
  if (fsDitherer) fsDitherer->reset();
  if (atkinsonDitherer) atkinsonDitherer->reset();

  return BmpReaderError::Ok;
}

bool Bitmap::lacksGrayCopy(const std::string& path) {
  HalFile file;
  if (!Storage.openFileForRead("BMP", path, file)) return false;
  Bitmap bitmap(file);
  if (bitmap.parseHeaders() != BmpReaderError::Ok || file.size() < bitmap.dataEnd()) return true;
  if (bitmap.getBpp() > 2 || Storage.exists((path + ".nogray").c_str())) return false;
  Bitmap gray(file, false, false, bitmap.dataEnd());
  return gray.parseHeaders() != BmpReaderError::Ok || gray.getBpp() != 8 || gray.getWidth() != bitmap.getWidth() ||
         gray.getHeight() != bitmap.getHeight() || file.size() < gray.dataEnd();
}
