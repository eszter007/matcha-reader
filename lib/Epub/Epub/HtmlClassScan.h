#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "css/CssClassFilter.h"

// Streams an (X)HTML file and adds the name of every class attribute to `out`, which then filters the CSS cache load
// down to the rules the chapter can use. Stops after `maxNames` different names. Returns how many were added, or
// nothing on a read error or OOM: `out` then misses names.
std::optional<size_t> collectHtmlClasses(const std::string& path, CssClassFilter& out, size_t maxNames = SIZE_MAX);
