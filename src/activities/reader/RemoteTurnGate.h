#pragma once

// Whether a Bluetooth remote's press may reach the book in front, as a device key would: never while
// the page is still on its way to the panel, never between two chapters (no page is loaded, so a page
// turn would jump over the new chapter), and never while a toolbar, panel or end-of-book menu over the
// page owns the device keys.
constexpr bool remoteTurnAccepted(const bool pageShown, const bool rendering, const bool betweenChapters,
                                  const bool inputOverPage) {
  return pageShown && !rendering && !betweenChapters && !inputOverPage;
}
