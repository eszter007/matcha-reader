#pragma once

#include <HalStorage.h>

#include <string>

// What a StarDict .ifo file says about its dictionary.
struct IfoFacts {
  bool offsets64 = false;        // idxoffsetbits=64 (unsupported)
  bool htmlDefinitions = false;  // sametypesequence=h or x (HTML or XDXF)
  std::string bookName;          // bookname=, shown in the definition panel's footer
  bool inlineTypes = false;      // no sametypesequence: each field carries its own type byte
};

// Reads the "key=value" lines in small pieces, the first 2 KB only: the headers are tiny. An empty
// file leaves the defaults.
IfoFacts readIfoFacts(HalFile& ifo);
