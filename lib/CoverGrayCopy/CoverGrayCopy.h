#pragma once

#include <string>

namespace coverGrayCopy {

// Gray-UI builds only. Stores an 8-bit gray copy of a JPEG or PNG after the pixels of the 1- or 2-bit BMP
// already made from it, for the 16-level sleep screen. When the image can never be converted, a "<bmpPath>.nogray"
// marker stops later attempts.
// Returns false only when the BMP itself is damaged.
bool add(const std::string& imagePath, const std::string& bmpPath, bool cropped);

}  // namespace coverGrayCopy
