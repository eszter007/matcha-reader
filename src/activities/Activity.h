#pragma once
#include <Logging.h>

#include <cassert>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

class ReaderActivity;

#include "ActivityManager.h"  // for using the ActivityManager singleton
#include "ActivityResult.h"
#include "GfxRenderer.h"
#include "MappedInputManager.h"
#include "RenderLock.h"
#include "util/ScreenshotInfo.h"

// The screens ActivityManager treats in a special way.
enum class ScreenKind : uint8_t {
  Other,
  Home,
  HomeLauncher,  // a plugin app shown in place of Home
  FileBrowser,
  Library,
  Plugins,
  OpdsBrowser,
  FileTransfer,
  Settings,
  NetworkModeSelection,
  LightPanel,
  Sleep
};

class Activity {
  friend class ActivityManager;

 protected:
  std::string name;
  GfxRenderer& renderer;
  MappedInputManager& mappedInput;

  ActivityResultHandler resultHandler;
  ActivityResult result;

 public:
  explicit Activity(std::string name, GfxRenderer& renderer, MappedInputManager& mappedInput)
      : name(std::move(name)), renderer(renderer), mappedInput(mappedInput) {}
  virtual ~Activity() = default;
  virtual void onEnter();
  virtual void onExit();
  // Last chance to queue activity-owned state before sleep events are drained.
  virtual void prepareForSleep() {}
  // Called on the loop task before the activity is replaced, without the render lock: stop
  // long render-task work so the replacement does not wait for it.
  virtual void onLeaving() {}
  virtual void loop() {}

  virtual void render(RenderLock&&) {}

  // If immediate is true, the update will be triggered immediately.
  // Otherwise, it will be deferred until the end of the current loop iteration.
  virtual void requestUpdate(bool immediate = false);

  // Request an immediate render and block until it completes.
  virtual void requestUpdateAndWait();

  virtual bool skipLoopDelay() { return false; }  // called with the render lock held
  virtual bool preventAutoSleep() { return false; }
  // Exclusive storage activities suspend global controls and normal activity
  // transitions so no filesystem code races a raw SD-card owner.
  virtual bool requiresExclusiveStorageLoop() const { return false; }
  virtual bool isReaderActivity() const { return false; }
  // The ReaderActivity behind this screen, or null. isReaderActivity() is also true for screens
  // that only act like a reader (clip selection, manga), so never cast on that alone.
  virtual ReaderActivity* asReaderActivity() { return nullptr; }
  virtual bool acceptsRemoteInput() const { return false; }
  // Returns true when the activity schedules its own forced refresh.
  virtual bool handleForcedRefresh() { return false; }
  // The Sync Insights & Clock shortcut over this book: starts its progress sync with the clock and
  // Insights added. False when the screen has no book position to sync.
  virtual bool startShortcutSync() { return false; }
  // A dictionary panel or word selection over a page: closes itself and the panels it was opened
  // from. They draw on the page left in the framebuffer, with the book's fonts, so they cannot
  // stay under a screen that takes either. False for every other screen.
  virtual bool closeOverPage() { return false; }
  // Whether this screen keeps the font decompressor's 24KB glyph slab while it is in front. The
  // slab speeds up redraws of small screens; a screen that needs contiguous heap more (a book page,
  // Word Lookup) answers false. Applied by the render task before each render.
  virtual bool wantsGlyphSlab() const { return true; }
  // Whether this screen's frames go out as 16-level images on panels that take one (see
  // GfxRenderer::beginGrayFrame). Book pages and screens with their own grayscale passes opt out.
  virtual bool wantsGrayFrame() const { return !isReaderActivity(); }
  virtual ScreenKind kind() const { return ScreenKind::Other; }
  virtual bool handleHomeGesture() { return false; }
  virtual ScreenshotInfo getScreenshotInfo() const { return {}; }

  // Start a new activity without destroying the current one
  // Note: requestUpdate() will be invoked automatically once resultHandler finishes
  // Without an activity (it did not fit in memory) showLowMemory() runs instead, and resultHandler never does.
  void startActivityForResult(std::unique_ptr<Activity>&& activity, ActivityResultHandler resultHandler);

  // Says that there is not enough memory for the next screen, then draws this one again.
  void showLowMemory();

  // Set the result to be passed back to the previous activity when this activity finishes
  void setResult(ActivityResult&& result);

  // Finish this activity and return to the previous one on the stack (if any)
  static void finish();

  // Finish with a cancelled result: the caller closes too (a panel's "back to the book").
  void finishCancelled();

  // Convenience method to facilitate API transition to ActivityManager
  // TODO: remove this in near future
  static void onGoHome(HomeMenuItem item = HomeMenuItem::NONE);
  static void onSelectBook(const std::string& path);
};
