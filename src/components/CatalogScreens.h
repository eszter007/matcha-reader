#pragma once
#include <initializer_list>

#include "UiAppHost.h"

class GfxRenderer;

// Shared FreeInkUI screen builders for the network catalog activities (the
// OPDS book browser and the SD-plugin catalogs). Both are UiAppHost state
// machines whose states share the same themed chrome: a header band over the
// button hints, centered status/message blocks, a download-progress screen,
// and centered status messages.

// Content insets below the header; bandBelow and bottomInset as in catalogScreenHeader().
freeink::ui::Insets catalogContentMargin(bool bandBelow = false, int bottomInset = -1);

// Draw the unified themed header (status band, title, rule, and a back button
// on touch boards) and reserve the button-hint band below the content. A
// trailing icon (e.g. search) becomes a header button.
// bandBelow: a tab band follows directly under the header (a catalog shown as one of the
// Library's tabs), so the header draws no rule and leaves no gap. bottomInset replaces the
// button-hint band where something else sits at the bottom (the tab bar); negative keeps it.
// showBack: false at a tab's own root, where the bar replaces the back button (HomeTabBar::showsBackButton).
void catalogScreenHeader(UiAppHost::UiScreen& screen, const GfxRenderer& renderer, const char* title,
                         const freeink::ui::BitmapRef& trailingIcon = {},
                         freeink::ui::ActionId trailingAction = freeink::ui::NO_ACTION, bool bandBelow = false,
                         int bottomInset = -1, bool showBack = true);

// One line of a centered message block; bold marks a heading line.
struct CatalogLine {
  const char* text{};
  bool bold = false;
};

// Vertically centered stack of short lines in the remaining content band
// (error screens, completion notices, sign-in hints).
void catalogCenteredBlock(UiAppHost::UiScreen& screen, std::initializer_list<CatalogLine> lines);

// Centered download screen: heading, item title, download progress and, when
// cancelAction is a real action, a Cancel button. A progress bar is shown when
// the total is known (total > 0), otherwise a running byte count.
void catalogDownloadScreen(UiAppHost::UiScreen& screen, const char* status, size_t progress, size_t total,
                           freeink::ui::ActionId cancelAction = freeink::ui::NO_ACTION);
