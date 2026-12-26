#include "LibraryIndexRefresh.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <LibraryBuilder.h>
#include <LibraryIndexFile.h>
#include <Logging.h>
#include <Memory.h>

#include "CrossPointSettings.h"
#include "RenderLock.h"
#include "components/UITheme.h"

void ensureLibraryIndex(GfxRenderer& renderer) {
  const bool readMetadata = SETTINGS.libraryUseMetadata != 0;
  if (!library::isLibraryIndexDirty()) {
    // Too large for the stack.
    auto index = makeUniqueNoThrow<library::LibraryIndexFile>();
    if (index && index->open(library::libraryIndexPath()) && index->header().metadataEnabled == readMetadata) return;
  }
  {
    RenderLock lock;
    GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
  }
  library::BuildStats stats;
  if (!library::buildLibraryIndex("/", stats, readMetadata)) LOG_ERR("LIB", "Library index build failed");
}
