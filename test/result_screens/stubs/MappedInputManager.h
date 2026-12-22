#pragma once

#include <vector>

// One frame per update(): the edges and the held state of Back and Confirm, a tap, a Home gesture.
class MappedInputManager {
 public:
  enum class Button { Back, Confirm };
  struct Frame {
    bool pressed[2] = {};
    bool released[2] = {};
    bool held[2] = {};
    bool tapped = false;
    bool home = false;
  };
  mutable std::vector<Frame> script;
  mutable Frame frame;

  void update(bool = false) const {
    frame = Frame{};
    if (script.empty()) return;
    frame = script.front();
    script.erase(script.begin());
  }
  bool wasPressed(Button b) const { return frame.pressed[static_cast<int>(b)]; }
  bool wasReleased(Button b) const { return frame.released[static_cast<int>(b)]; }
  bool isPressed(Button b) const { return frame.held[static_cast<int>(b)]; }
  bool wasScreenTapped(int&, int&) const { return frame.tapped; }
  bool wasHomeGesture() const { return frame.home; }
};
