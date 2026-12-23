#pragma once

#include <memory>

#include "util/ProgressFile.h"

class Epub;
class GfxRenderer;
struct CrossPointPosition;

// The place in an EPUB that a position fetched by an Insights sync stands for (syncedPosition).
namespace syncedplace {

// Whether `remote` lies past the saved spot. Chapter, then the text offset, then the share of the chapter's
// pages; percentages of the whole book are not compared, since one is weighted by bytes and the other by
// pages. When the chapter matches and neither can be compared, it is not taken as ahead: Smart never moves
// back on a guess.
bool aheadOf(const CrossPointPosition& remote, const ProgressFile::SavedSpot& saved);

// The place the book's position maps to, and its percent here; false when the book has none, or has been
// read past it here (then it is dismissed). Takes the render lock, since it may lay out a chapter.
bool map(const std::shared_ptr<Epub>& epub, GfxRenderer& renderer, CrossPointPosition& out, int& percent);

// Makes that place the book's saved progress, so the next load opens there, and settles the position.
bool write(const std::shared_ptr<Epub>& epub, GfxRenderer& renderer);

}  // namespace syncedplace
