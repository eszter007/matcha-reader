#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// A book whose images are described by their names:
//   images/640x480.png        a PNG header of that size
//   images/640x480-late.png   no size in the header: only the extracted file gives it
//   images/missing.png        not in the book
class Epub {
 public:
  std::string language;
  const std::string& getLanguage() const { return language; }

  static std::vector<uint8_t> pngHeader(const unsigned width, const unsigned height) {
    std::vector<uint8_t> bytes = {0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    for (const unsigned value : {width, height}) {
      for (int shift = 24; shift >= 0; shift -= 8) bytes.push_back(static_cast<uint8_t>(value >> shift));
    }
    return bytes;
  }

  template <typename Output>
  bool readItemContentsToStream(const std::string& path, Output& output, size_t, bool allowEarlyStop = false) const {
    const std::string name = path.substr(path.rfind('/') + 1);
    unsigned width = 0;
    unsigned height = 0;
    if (std::sscanf(name.c_str(), "%ux%u", &width, &height) != 2) return false;
    const std::vector<uint8_t> bytes = name.find("-late") != std::string::npos
                                           ? std::vector<uint8_t>(name.begin(), name.end())
                                           : pngHeader(width, height);
    return output.write(bytes.data(), bytes.size()) == bytes.size() || allowEarlyStop;
  }
};
