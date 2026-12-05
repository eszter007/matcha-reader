#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Whole cover thumbnail files kept in PSRAM, so Home, the Library and the end-of-book screen draw
// a cover they showed before without touching the SD card. Boards without PSRAM get nothing: get()
// returns null and callers read the file as before.
//
// Memory is a single bump arena: entries are never freed one by one, so a pointer from get() stays
// valid until the arena is reset, which only get() does when it is full. Only the render task calls
// get(), and it draws one cover at a time, so a reset cannot pull a buffer out from under a draw.
namespace CoverCache {

// The cached bytes of the BMP at `path`, loading it on a miss. Null without PSRAM, for a file that
// is missing or too large, or when the cache cannot hold it.
const uint8_t* get(const std::string& path, size_t& size);

// Loads `path` if it is not cached yet, without returning it (idle prefetch).
void warm(const std::string& path);

// Forgets `path`. Call after its file is rewritten or removed.
void invalidate(const std::string& path);

}  // namespace CoverCache
