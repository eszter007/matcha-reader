#pragma once

// Annotations for Clang's thread safety analysis (-Wthread-safety): which lock guards a member, which lock
// a function needs. The simulator's CMake build checks them; GCC, which builds the firmware, sees nothing.
#if defined(__clang__)
#define THREAD_ANNOTATION(x) __attribute__((x))
#else
#define THREAD_ANNOTATION(x)
#endif

#define THREAD_CAPABILITY(name) THREAD_ANNOTATION(capability(name))
#define THREAD_SCOPED_CAPABILITY THREAD_ANNOTATION(scoped_lockable)
// A member that may only be read or written with the lock held.
#define GUARDED_BY_LOCK(lock) THREAD_ANNOTATION(guarded_by(lock))
// A function whose caller holds the lock.
#define NEEDS_LOCK(lock) THREAD_ANNOTATION(requires_capability(lock))
#define ACQUIRES_LOCK(lock) THREAD_ANNOTATION(acquire_capability(lock))
// The function tries to take the lock. Its caller does not hold it yet: the analysis reports a second lock inside
// the first, although RenderLock allows that at run time.
#define MAY_ACQUIRE_LOCK(lock) THREAD_ANNOTATION(locks_excluded(lock))
#define RELEASES_LOCK(...) THREAD_ANNOTATION(release_capability(__VA_ARGS__))
#define CONFIRMS_LOCK(lock) THREAD_ANNOTATION(assert_capability(lock))
// Not checked. Say why at each use.
#define NO_LOCK_CHECK THREAD_ANNOTATION(no_thread_safety_analysis)
