#include "FileChanges.h"

#include <LibraryBuilder.h>

#include "BookCacheUtils.h"
#include "SdCardFontSystem.h"
#include "components/CoverWorker.h"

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
  CoverWorker::forget(to);
  sleepImageChanged(to);
}

}  // namespace filechanges
