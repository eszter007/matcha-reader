#pragma once

#include <cstdint>
#include <memory>

#include "CallRef.h"

class Epub;
class GfxRenderer;
class ReaderGlyphWarm;
class RenderYield;
struct ReaderRenderSpec;

// Lays out the next chapter while the last pages of this one are on screen, so that the turn into it
// does not wait for a multi-second build with an Indexing popup. Runs on the render task, under the
// render lock, and gives way to input.
class NextChapterBuild {
 public:
  explicit NextChapterBuild(GfxRenderer& renderer) : renderer(renderer) {}

  // The open chapter, whole, and the page shown. The references are only used during the call.
  // cppcheck-suppress-begin uninitMemberVarNoCtor ; references: a Job without them does not compile
  struct Job {
    const std::shared_ptr<Epub>& epub;
    int spine = 0;
    int page = 0;
    int pageCount = 0;
    bool vertical = false;
    const CallRef<ReaderRenderSpec>& spec;
  };
  // cppcheck-suppress-end uninitMemberVarNoCtor
  // Does nothing before the chapter's last pages. A build empties the font caches first.
  void run(const Job& job, RenderYield& yield, ReaderGlyphWarm& glyphWarm);

  // Another chapter or layout: failed builds may be tried again.
  void forgetFailures() { failures = 0; }

 private:
  enum class Result : uint8_t { Built, Cancelled, Failed };
  int builtPageCount(const Job& job, int spine) const;  // -1: not laid out
  Result build(const Job& job, int spine, const RenderYield& yield) const;

  static constexpr uint8_t MAX_FAILURES = 2;

  GfxRenderer& renderer;
  // Set when the heap was too tight or a build was cancelled or failed. Without it the attempt repeats
  // on every render of the chapter's last pages, and each one empties the font caches (cold glyphs on
  // the next turn) for nothing -- observed on device firing at 1Hz+ with maxAlloc pinned at one value.
  uint32_t backoffUntilMs = 0;
  // Since the reader entered this chapter. After the last one the next chapter is left to the build on
  // arrival.
  uint8_t failures = 0;
};
