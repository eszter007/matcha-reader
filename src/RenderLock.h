#pragma once

#include "ThreadSafety.h"

class Activity;  // forward declaration

// Names the rendering mutex in the annotations below and in the members it guards. Never defined: only
// Clang's thread safety analysis reads it.
class THREAD_CAPABILITY("render lock") RenderMutex {};
extern RenderMutex renderMutex;

// A member that may only be used, and a function that may only be called, with the render lock held.
#define GUARDED_BY_RENDER_LOCK GUARDED_BY_LOCK(renderMutex)
#define NEEDS_RENDER_LOCK NEEDS_LOCK(renderMutex)

// RAII helper to lock rendering mutex for the duration of a scope.
class THREAD_SCOPED_CAPABILITY RenderLock {
  bool isLocked = false;  // true only when THIS object owns the mutex and must release it
  // True when the constructor found the lock already held BY THIS TASK. The guarantee the
  // caller wanted (nobody else renders while I work) holds, but the release belongs to the
  // outermost lock -- see the constructors for why nesting happens at all.
  bool nested = false;

 public:
  // Called once, by the ActivityManager constructor, before any lock is taken.
  static void createMutex();
  // True when the calling task is already the mutex holder (see the constructors).
  static bool heldByCurrentTask();

  // Tag for the non-blocking constructor below.
  struct Try {};

  explicit RenderLock() ACQUIRES_LOCK(renderMutex);
  explicit RenderLock(Activity&) ACQUIRES_LOCK(renderMutex);  // unused for now, but keep for compatibility
  // Non-blocking acquire (zero timeout): check held() for the outcome. On failure the object is
  // inert -- the destructor releases nothing. This exists because peek()-then-RenderLock has a
  // TOCTOU window: another task can take the mutex between the check and the constructor, turning
  // the "guarded" acquire into a full block. Use this from any task that must never wait on a
  // render (e.g. the input-polling loop task).
  explicit RenderLock(Try) MAY_ACQUIRE_LOCK(renderMutex);
  // Waits at most `ms` for the lock: for input that must not be misread, nor wait on a long build.
  struct TryFor {
    unsigned long ms;
  };
  explicit RenderLock(TryFor) MAY_ACQUIRE_LOCK(renderMutex);
  RenderLock(const RenderLock&) = delete;
  RenderLock& operator=(const RenderLock&) = delete;
  ~RenderLock() RELEASES_LOCK();
  // To the analysis, asking counts as holding: it cannot follow the answer. So it finds a Try lock that is
  // never checked, not a use in the branch where held() was false.
  bool held() const CONFIRMS_LOCK(renderMutex) { return isLocked || nested; }
  void unlock() RELEASES_LOCK();
  static bool peek();
};
