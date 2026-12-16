#pragma once
#include <functional>
#include <string>

#include "activities/Activity.h"
#include "components/OptionPopup.h"

// Optional layout for a ConfirmationActivity.
struct ConfirmationStyle {
  bool cancelOnly = false;   // one button (the cancel label) that only closes the dialog
  bool messageBody = false;  // body as wrapped message text instead of a bold headline
};

class ConfirmationActivity : public Activity {
 private:
  // Input data
  std::string heading;
  std::string body;
  std::string cancelLabel;
  std::string confirmLabel;

  OptionPopup confirmPopup;
  ConfirmationStyle style;

 public:
  ConfirmationActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, const std::string& heading,
                       const std::string& body, const std::string& cancelLabel = {},
                       const std::string& confirmLabel = {}, ConfirmationStyle style = {});

  void onEnter() override;
  void loop() override;
  void render(RenderLock&& lock) override;
};
