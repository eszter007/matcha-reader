#pragma once

#include <HalStorage.h>

#include <cstddef>
#include <cstdio>

// The folder a language's dictionary lives in: /.dictionaries/<folder> or /dictionaries/<folder>,
// whichever exists (the hidden one first). With neither, the root the card already has, the hidden
// one first. The reader and the installer both use this, so downloads land where lookups read.
inline void dictLanguageDir(const char* folder, char* out, const size_t size) {
  snprintf(out, size, "/.dictionaries/%s", folder);
  if (Storage.exists(out)) return;
  snprintf(out, size, "/dictionaries/%s", folder);
  if (Storage.exists(out) || !Storage.exists("/.dictionaries")) return;
  snprintf(out, size, "/.dictionaries/%s", folder);
}
