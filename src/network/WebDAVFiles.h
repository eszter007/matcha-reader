#pragma once

#include <string>

// The file work behind WebDAV's PUT, MOVE and COPY, apart from the request handling so that host tests
// can run it. Paths come decoded, normalized and checked for protected names.
namespace davfiles {

struct Reply {
  int status;
  const char* text;  // body of an error reply, empty on success
};

// Both keep an existing destination until the new file is in place.
Reply move(const std::string& src, const std::string& dst, bool overwrite);
Reply copy(const std::string& src, const std::string& dst, bool overwrite);

// A new file is written to tempPath() and then replaces the file at `path`. A font uses "<font>.part", as
// a web upload does, so the font scan can finish an interrupted replace.
std::string tempPath(const std::string& path);
// Call before writing the temp file. False if an interrupted font replace could not be undone.
bool prepareReplace(const std::string& path);
bool replaceWithTemp(const std::string& path);
// After a failed write or replace. `existed` tells if there was a file at `path` before: when it is gone,
// the temp file is the only copy left and stays.
void discardTemp(const std::string& path, bool existed);

}  // namespace davfiles
