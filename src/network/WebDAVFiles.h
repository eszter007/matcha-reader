#pragma once

#include <string>

// The file work behind WebDAV's MOVE, apart from the request handling so that host tests
// can run it. Paths come decoded, normalized and checked for protected names.
namespace davfiles {

struct Reply {
  int status;
  const char* text;  // body of an error reply, empty on success
};

// Keeps an existing destination until the new file is in place.
Reply move(const std::string& src, const std::string& dst, bool overwrite);

}  // namespace davfiles
