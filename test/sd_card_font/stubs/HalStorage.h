#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

inline std::vector<uint8_t> sdFontTestFile;
inline size_t sdFontTestReads = 0;
inline bool sdFontTestOpens = true;  // false: openFileForRead() fails
// Seeks and reads are counted from 1; the one numbered sdFontTestFailOp fails (0: none).
inline size_t sdFontTestOps = 0;
inline size_t sdFontTestFailOp = 0;
// Called before every seek, so a test can change the file between two passes.
inline void (*sdFontTestOnSeek)() = nullptr;

struct SdFontTestEsp {
  size_t largestBlock = 200 * 1024;
  size_t getFreeHeap() const { return 200 * 1024; }
  size_t getMaxAllocHeap() const { return largestBlock; }
};
inline SdFontTestEsp ESP;
inline uint32_t millis() { return 0; }

class HalFile {
 public:
  bool seekSet(size_t position) {
    if (sdFontTestOnSeek) sdFontTestOnSeek();
    if (++sdFontTestOps == sdFontTestFailOp) return false;
    position_ = position;
    return opened_ && position <= sdFontTestFile.size();
  }
  int read(void* output, size_t count) {
    if (++sdFontTestOps == sdFontTestFailOp) return 0;
    if (!opened_ || position_ > sdFontTestFile.size()) return 0;
    count = std::min(count, sdFontTestFile.size() - position_);
    std::memcpy(output, sdFontTestFile.data() + position_, count);
    position_ += count;
    sdFontTestReads++;
    return static_cast<int>(count);
  }
  void close() { opened_ = false; }
  void open() {
    opened_ = true;
    position_ = 0;
  }
  // The fork keeps the font file open across reads and asks before reusing the handle.
  bool isOpen() const { return opened_; }
  size_t fileSize() const { return sdFontTestFile.size(); }

 private:
  size_t position_ = 0;
  bool opened_ = false;
};

class HalStorage {
 public:
  bool openFileForRead(const char*, const char*, HalFile& file) {
    if (sdFontTestOpens) file.open();
    return sdFontTestOpens;
  }
};
inline HalStorage Storage;
