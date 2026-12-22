#pragma once

#include <string>

// The folder finished books are moved into (the setting Move Finished Books to Read Folder).
namespace finishedbooks {

// True for a path inside the folder, not for the folder itself. Allocates nothing: the reader's loop asks.
bool isInside(const std::string& path);

// A free path for the book in the folder: "name.epub", then "name (2).epub" and so on. Makes the folder.
std::string freePathFor(const std::string& srcPath);

// Moves a closed book with its sidecar files, cache folder, bookmarks, clippings and insights, and
// points the recent books and the resume book at the new path. When the book, its clippings or a sidecar
// cannot be moved, the book stays at the old path and moved sidecars go back to it; a file that
// cannot go back stays in the folder and is logged. A cache folder, bookmarks or insights that cannot
// be moved only log an error.
void move(const std::string& srcPath, const std::string& dstPath, const std::string& oldCachePath);

}  // namespace finishedbooks
