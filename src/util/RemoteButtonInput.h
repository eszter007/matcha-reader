#pragma once

// What a remote button can open or mark on the page of a book.
enum class RemoteShortcut { None, ReaderMenu, SaveQuote, Bookmark, Footnotes, Dictionary };
inline constexpr RemoteShortcut kLastRemoteShortcut = RemoteShortcut::Dictionary;

// One logical click per main-loop frame; never carry it into a newly opened screen.
enum class RemoteButton {
  None,
  Confirm,
  Back,
  Next,
  Previous,
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
  Home,
#endif
};

struct RemoteButtonInput {
  RemoteButton button = RemoteButton::None;

  bool click(const RemoteButton next) {
    if (next == RemoteButton::None || button != RemoteButton::None) return false;
    button = next;
    return true;
  }
  void reset() { button = RemoteButton::None; }
};
