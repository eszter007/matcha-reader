#include "FileChanges.h"

#include <LibraryBuilder.h>

#include "BookCacheUtils.h"
#include "SdCardFontSystem.h"

namespace filechanges {

void written(const char* path) {
  sdFontSystem.noteFileChange(path);
  clearBookContentCache(path);
  sleepImageChanged(path);
  if (library::isLibraryBookFile(path)) library::markLibraryIndexDirty();
}

void moved(const char* from, const char* to) {
  sdFontSystem.noteFileChange(from);
  sdFontSystem.noteFileChange(to);
  sleepImageChanged(to);
}

}  // namespace filechanges
