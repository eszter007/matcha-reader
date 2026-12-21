#pragma once

#include <cstddef>
#include <string>
#include <vector>

// Stream an (X)HTML file and collect its distinct class-attribute tokens (case-insensitive,
// bounded). Rolling prefix matching handles `class="` split across read-chunk boundaries.
// Used to filter the CSS cache load down to the chapter's actual vocabulary. On a read error or
// OOM, `out` is left empty: the caller then loads the CSS cache unfiltered.
void collectHtmlClasses(const std::string& path, std::vector<std::string>& out, size_t maxOut);
