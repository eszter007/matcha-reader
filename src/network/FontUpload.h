#pragma once

#include <HalStorage.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

// One font file being uploaded. The data goes to "<path>.part" and replaces the font at `path`
// only when all of it is on the card, so a failed upload leaves an installed font as it was.
class FontUpload {
 public:
  static constexpr const char* CARD_ERROR = "Could not write to the SD card. It may be full.";

  // isVector: a .ttf/.otf file, otherwise a .cpfont file. Returns false if the upload cannot start.
  bool begin(const char* path, bool isVector);
  bool active() const { return buffer != nullptr; }

  // Returns false after a failed write or if this is not a font; the upload has then ended.
  bool write(const uint8_t* data, size_t length);

  // Call after the last data. Returns true once the font is in place.
  bool finish();

  // Why the last upload failed, as text for the web page. Valid after one of the calls above returned false.
  const char* error() const { return failure; }

  // Drops an upload in progress. Does nothing after finish().
  void abort();

 private:
  static constexpr size_t BUFFER_SIZE = 4096;

  std::string partPath() const { return fontPath + ".part"; }
  bool flush();

  const char* failure = "";
  HalFile file;
  std::string fontPath;
  bool replaces = false;              // a font is installed at fontPath
  std::unique_ptr<uint8_t[]> buffer;  // Batches the small network chunks into larger card writes
  size_t bufferPos = 0;
  bool isVector = false;
  bool magicChecked = false;
};
