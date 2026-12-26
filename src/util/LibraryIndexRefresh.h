#pragma once

class GfxRenderer;

// Rebuilds the library index, as the Library screen would, when it is missing or a firmware update, a book transfer or
// the metadata setting left it stale. Shows a popup while it does. Loop task, without the RenderLock.
void ensureLibraryIndex(GfxRenderer& renderer);
