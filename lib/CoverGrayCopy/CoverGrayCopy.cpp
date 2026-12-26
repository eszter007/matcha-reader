#include <HalDisplay.h>

#if CROSSPOINT_GRAY_UI

#include <Bitmap.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <JpegToBmpConverter.h>
#include <PngToBmpConverter.h>

#include "CoverGrayCopy.h"

bool coverGrayCopy::add(const std::string& imagePath, const std::string& bmpPath, const bool cropped) {
  HalFile bmp = Storage.open(bmpPath.c_str(), O_RDWR);
  if (!bmp) return Storage.exists(bmpPath.c_str());
  Bitmap base(bmp);
  if (base.parseHeaders() != BmpReaderError::Ok || bmp.size() < base.dataEnd()) return false;
  if (base.getBpp() > 2) return true;

  HalFile src;
  if (!bmp.seek(base.dataEnd()) || !Storage.openFileForRead("CVR", imagePath, src)) return true;

  bool added = false;
  bool unsupported = true;  // neither a JPEG nor a PNG
  if (FsHelpers::hasJpgExtension(imagePath)) {
    added = JpegToBmpConverter::jpegFileToGray8BmpStream(src, bmp, cropped, &unsupported);
  } else if (FsHelpers::hasPngExtension(imagePath)) {
    added = PngToBmpConverter::pngFileToGray8BmpStream(src, bmp, cropped, &unsupported);
  }
  if (!added && unsupported) {
    HalFile marker;
    Storage.openFileForWrite("CVR", bmpPath + ".nogray", marker);
  }
  return true;
}

#endif
