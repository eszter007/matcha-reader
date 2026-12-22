#pragma once

#include <cstdint>

#include "components/UiAppHost.h"

class GfxRenderer;

// The one tab band every screen with top tabs draws: FreeInkUI's tabBar with the active theme's
// treatment (Cover Grid pills, Lyra's band wash and underline, RoundedRaff's full-slot pills).
// It takes the band off the top of the screen's remaining content and registers the tabs as
// touch targets under `action`, so drawing and hit-testing cannot drift apart.
namespace UiTabBand {

struct Options {
  // Dispatched with the tab's value when a tab is tapped.
  freeink::ui::ActionId action = 0;
  // The button cursor is on the band.
  bool focused = false;
  bool hasTouch = false;
  // When > 0, each pill is capped at its label width plus this padding per side, centred in its
  // equal-width slot (RoundedRaff; Lyra tabs are label-width already).
  int16_t pillMaxPad = 0;
  // Size the pills as if a sort arrow were showing, so a band drawn by another screen without the
  // arrow (the list library's Files tab) matches the sorted one.
  bool reserveIndicator = false;
};

// Whether the band draws the rule along its top edge itself (Lyra), full width. A header sitting
// on the band then draws none: its own rule is inset from the screen edges, and two would stack.
bool drawsTopRule();

void build(UiAppHost::UiScreen& screen, const GfxRenderer& renderer, const freeink::ui::TabItem* tabs, int count,
           const Options& options);

}  // namespace UiTabBand
