#include <gtest/gtest.h>

#include <vector>

#include "activities/SuccessAutoClose.h"

unsigned long testNowMs = 1000;

namespace {
using Button = MappedInputManager::Button;
using Frame = MappedInputManager::Frame;

Frame press(const Button b) {
  Frame f;
  f.pressed[static_cast<int>(b)] = f.held[static_cast<int>(b)] = true;
  return f;
}
Frame hold(const Button b) {
  Frame f;
  f.held[static_cast<int>(b)] = true;
  return f;
}
Frame release(const Button b) {
  Frame f;
  f.released[static_cast<int>(b)] = true;
  return f;
}
// A back swipe or a tap on the header's back button: both edges in one frame.
Frame backGesture() {
  Frame f;
  f.pressed[0] = f.released[0] = true;
  return f;
}
Frame tap() {
  Frame f;
  f.tapped = true;
  return f;
}

// The activity loop: one update per pass, and the list underneath runs from the pass after the
// result screen closed. Returns how often each of the two reacted.
struct Reactions {
  int closed = 0;
  int parent = 0;
};
Reactions run(const std::vector<Frame>& script, const ResultKeys keys, const unsigned long successAt = 0) {
  MappedInputManager input;
  input.script = script;
  Reactions r;
  while (!input.script.empty()) {
    input.update();
    testNowMs += 10;
    if (r.closed == 0) {
      if (resultScreenClosed(input, keys, successAt)) r.closed++;
    } else if (input.wasReleased(Button::Back) || input.wasReleased(Button::Confirm) || input.frame.tapped) {
      r.parent++;
    }
  }
  return r;
}

class ResultScreens : public ::testing::Test {
 protected:
  void SetUp() override { testNowMs = 1000; }
};
}  // namespace

TEST_F(ResultScreens, OnePressClosesOnlyTheResultScreen) {
  const auto r = run({press(Button::Back), hold(Button::Back), release(Button::Back), {}}, ResultKeys::Back);
  EXPECT_EQ(r.closed, 1);
  EXPECT_EQ(r.parent, 0);
}

TEST_F(ResultScreens, TouchClosesOnlyTheResultScreen) {
  for (const Frame& touch : {backGesture(), tap()}) {
    const auto r = run({touch, {}, {}}, ResultKeys::Back);
    EXPECT_EQ(r.closed, 1);
    EXPECT_EQ(r.parent, 0);
  }
}

TEST_F(ResultScreens, ConfirmClosesOnlyWhereAsked) {
  const std::vector<Frame> script{press(Button::Confirm), release(Button::Confirm), {}};
  EXPECT_EQ(run(script, ResultKeys::Back).closed, 0);
  const auto r = run(script, ResultKeys::BackOrConfirm);
  EXPECT_EQ(r.closed, 1);
  EXPECT_EQ(r.parent, 0);
}

TEST_F(ResultScreens, ClosesByItselfAfterTwoSeconds) {
  MappedInputManager input;
  testNowMs = 1000 + SUCCESS_AUTO_CLOSE_MS - 1;
  EXPECT_FALSE(resultScreenClosed(input, ResultKeys::Back, 1000));
  testNowMs++;
  EXPECT_TRUE(resultScreenClosed(input, ResultKeys::Back, 1000));
  EXPECT_FALSE(resultScreenClosed(input, ResultKeys::Back));  // a failure waits for the user
}

TEST_F(ResultScreens, AButtonHeldWhenTheTimeIsUpDoesNotReachTheParent) {
  testNowMs = 1000 + SUCCESS_AUTO_CLOSE_MS - 15;
  for (const Button b : {Button::Back, Button::Confirm}) {
    const auto r = run({press(b), hold(b), hold(b), release(b), {}}, ResultKeys::Back, 1000);
    EXPECT_EQ(r.closed, 1);
    EXPECT_EQ(r.parent, 0);
  }
}
