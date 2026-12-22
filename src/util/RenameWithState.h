#pragma once

#include <string>

// Renaming a book moves its reading state with it. Cache directories and bookmark files are named
// from a hash of the book's PATH, so a rename that only touches the card leaves the old state
// orphaned and the book reopens at page one -- silently, which is the worst way to lose a
// bookmark. Renaming a FOLDER changes the path of every book inside it, so each one's state has
// to move too.
//
// The on-device file browser, the web file manager and WebDAV all go through here, so they cannot
// drift apart.
namespace renamestate {

// Moves `oldPath` to `newPath`, carrying the reading state of the book -- or of every book inside
// it, when the path is a folder. A manga folder IS a book and is treated as one rather than
// descended into.
//
// All-or-nothing: if any state move fails, everything already moved is put back and the rename
// itself is not attempted, so the card is never left with a book whose state lives under another
// book's name. Returns false with nothing changed in that case.
//
// A cache or bookmarks that a deleted book left under a new name give way to those of the renamed book.
// Bookmarks that another book still uses do not: the rename fails.
//
// `logTag` names the caller in log lines ("FileBrowser", "WEB").
bool renamePathWithState(const std::string& oldPath, const std::string& newPath, const char* logTag);

// renamePathWithState() for a move, where a file at `newPath` is replaced. It waits under a free name
// ("Book.replaced.epub") and is deleted, with its cache and clippings, only when the move is done. If the
// move fails, everything is put back. The two paths must not name the same file.
bool movePathWithState(const std::string& oldPath, const std::string& newPath, const char* logTag);

// A name next to `path` that nothing uses: "/a/Book.epub" gives "/a/Book.<mark>.epub". The extension stays,
// so the reading state of a book is found under this name too. Empty if ten names are taken.
std::string freeNameBeside(const std::string& path, const char* mark);

// Renames a file or folder to its own name in another letter case. FAT finds the old name under the new
// one and refuses the rename, so this goes through a free name ("Book.moving.epub").
bool changeCaseWithState(const std::string& oldPath, const std::string& newPath, const char* logTag);

}  // namespace renamestate
