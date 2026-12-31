#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "ReaderSession.h"
#include "sync/ReadingSessionLog.h"

// Feeds a ReaderSession from a reader's two tasks, writes it to the reading session log and emits it as
// the reader.session plugin event, the same way for every book type.
class ReaderSessionReporter {
 public:
  // Loop task, when a page turn was handled. Takes no lock: the session is owned by the render
  // task, which holds the render lock for the whole of a vertical chapter build, and waiting on
  // it here would stall every press made during the build. The outcome is parked and applied by
  // pageRendered(), just before the page it produced is counted.
  void noteTurn(bool forward, bool succeeded);

  // Render task, once a page is on the panel. progressBp: whole-book progress, 0..10000.
  void pageRendered(int progressBp);

  bool checkpointDue() const { return checkpointDue_.load(std::memory_order_acquire); }

  // Loop task, when checkpointDue(). Keeps a copy of a longer session on the card, as a restart or an empty battery
  // never gets to flush().
  void checkpoint(const std::string& bookPath, const std::string& title);

  // Records the session when it is worth reporting, then starts a new one. documentPath is the
  // file the event's document id is computed from: the book itself, or for a folder-based book a
  // file inside it.
  void flush(const std::string& bookPath, const std::string& documentPath, const std::string& title);

 private:
  enum : uint8_t { TURN_NONE, TURN_FORWARD, TURN_OTHER };
  readingSessionLog::Session logged() const;

  ReaderSession session_;
  uint32_t checkpointSeconds_ = 0;  // of session_, in the copy on the card
  std::atomic<bool> checkpointDue_{false};
  std::atomic<uint8_t> pendingTurn_{TURN_NONE};
};
