#pragma once

#include <string>

// Older firmware cut the bookmark file name of a manga folder at the last dot of its path, so "Vol. 1" and "Vol. 2"
// used "Vol.json", which "Vol" and "Vol.epub" use as well. A volume reads that file until it has one of its own.
namespace mangabookmarks {

// The key a bookmark file begins with once no other book reads it.
constexpr char OWN_KEY[] = "own";

// The file the manga book shared in older firmware and may still read. Empty when there is none, or another book has
// it to itself.
std::string sharedFile(const std::string& bookPath);

// Gives a manga book its own copy of the file it shared, if it has none yet. False if that failed; true for
// anything that is not a manga book.
bool takeOwnCopy(const std::string& bookPath, const char* tag);

// Does that for every volume that still reads the bookmark file of `bookPath`: call it before the file is
// written, moved or replaced. The folder is listed only while the file lacks OWN_KEY. False if a volume may have
// been left out.
bool giveCopies(const std::string& bookPath, const char* tag);

}  // namespace mangabookmarks
