#pragma once

#include <Epub/Page.h>

#include <cstdint>
#include <string>

// Writes a laid-out page as text, one element per row: everything the section cache keeps of it.
// README.md explains the format. Image paths are written without folder, the temporary folder of the run.
std::string dumpPage(const Page& page, const std::string& folder);

// Text as it stands in a snapshot: spaces and invisible characters are spelled out.
std::string visibleText(const char* text);
