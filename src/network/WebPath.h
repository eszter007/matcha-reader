#pragma once

#include <FsHelpers.h>
#include <HiddenItems.h>
#include <strings.h>

#include <cstdio>
#include <cstring>
#include <string>

// The rules for paths that arrive over the network, shared by the web page, the WebSocket upload and WebDAV.
namespace webpath {

// For a link in a reply. "+" is encoded too, since some clients read it as a space.
inline std::string percentEncode(const char* path) {
  const auto needsEscape = [](const unsigned char c) { return c > 127 || strchr(" %#?&+", c) != nullptr; };
  size_t length = 0;
  for (const char* p = path; *p; p++) length += needsEscape(*p) ? 3 : 1;
  std::string out;
  out.reserve(length);
  for (; *path; path++) {
    const auto c = static_cast<unsigned char>(*path);
    if (needsEscape(c)) {
      char hex[4];
      snprintf(hex, sizeof(hex), "%%%02X", c);
      out += hex;
    } else {
      out += *path;
    }
  }
  return out;
}

// "/a/b": absolute, "." and ".." resolved, no slash at the end. The root is "/".
inline std::string absolute(const std::string& path) {
  return "/" + FsHelpers::normalisePath(path.c_str());  // c_str(): a decoded NUL ends the path
}

// The card path a URL or its path part names. A "+" stays a "+": it means a space only in form data.
inline std::string fromUrl(const char* url) {
  if (const char* scheme = strstr(url, "://")) {
    url = strchr(scheme + 3, '/');
    if (!url) return "/";
  }
  return absolute(FsHelpers::decodeUriEscapes(url));
}

// True if a part of the path is one of the card's own bookkeeping folders, which no request may touch. With
// `dotNames`, a part that starts with a dot counts too.
inline bool isProtected(const char* path, const bool dotNames) {
  while (*path) {
    const char* const end = path + strcspn(path, "/");
    // SdFat skips leading spaces and drops trailing dots and spaces when it opens a name, and ignores
    // letter case, so check the name it would open.
    const char* first = path;
    const char* last = end;
    while (first < last && *first == ' ') first++;
    if (dotNames && first < last && *first == '.') return true;
    while (last > first && (last[-1] == '.' || last[-1] == ' ')) last--;
    const auto length = static_cast<size_t>(last - first);
    for (const char* item : FsHelpers::HIDDEN_ITEMS) {
      if (strlen(item) == length && strncasecmp(first, item, length) == 0) return true;
    }
    path = *end ? end + 1 : end;
  }
  return false;
}

}  // namespace webpath
