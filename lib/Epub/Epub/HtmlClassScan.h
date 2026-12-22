#pragma once

#include <string>

#include "css/CssClassFilter.h"

// Streams an (X)HTML file and adds the name of every class attribute to `out`, which then filters the CSS cache load
// down to the rules the chapter can use. False on a read error or OOM: `out` misses names, so the caller must load
// the CSS cache unfiltered.
bool collectHtmlClasses(const std::string& path, CssClassFilter& out);
