#pragma once

#include <HalStorage.h>
#include <JpegToBmpConverter.h>  // BmpConvertCancelFn

class Print;

class PngToBmpConverter {
  static bool pngFileToBmpStreamInternal(HalFile& pngFile, Print& bmpOut, int targetWidth, int targetHeight,
                                         bool oneBit, bool crop = true, bool originalThresholds = false,
                                         BmpConvertCancelFn shouldCancel = nullptr, void* cancelCtx = nullptr,
                                         bool gray8 = false, bool* outUnsupported = nullptr);

 public:
  static bool pngFileToBmpStream(HalFile& pngFile, Print& bmpOut, bool crop = true, bool originalThresholds = false);
  // The same picture as 8-bit grayscale, with the same size and crop
  // outUnsupported (optional): set true when this file can never be converted.
  static bool pngFileToGray8BmpStream(HalFile& pngFile, Print& bmpOut, bool crop = true,
                                      bool* outUnsupported = nullptr);
  static bool pngFileTo1BitBmpStreamWithSize(HalFile& pngFile, Print& bmpOut, int targetMaxWidth, int targetMaxHeight,
                                             BmpConvertCancelFn shouldCancel = nullptr, void* cancelCtx = nullptr);
};
