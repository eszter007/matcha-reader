#include "MangaPageGeometry.h"

#include <algorithm>

FullPageGeom computeFullPageGeom(const int imgWidth, const int imgHeight, int screenW, int screenH) {
  FullPageGeom g;

  // Rotate when the page's aspect doesn't match the screen's -- same
  // fill-the-screen behavior as panel-zoom (renderPanelZoom): this lets a
  // portrait manga page fill a landscape-oriented screen edge-to-edge
  // instead of shrinking to a small centered box. The user tilts the
  // device to read a rotated page. Pure math (no renderer access, so the
  // lock-free prefetch worker can call it): a 90-degree orientation change
  // is exactly a screen-dim swap, which is what the applying wrapper's
  // setOrientation((o+3)%4) produces via getScreenWidth/Height.
  const bool screenIsPortrait = screenH > screenW;
  const bool pageIsLandscape = imgWidth > imgHeight;
  g.rotated = screenIsPortrait == pageIsLandscape;
  if (g.rotated) {
    std::swap(screenW, screenH);
  }
  g.screenW = screenW;
  g.screenH = screenH;

  g.destWidth = imgWidth;
  g.destHeight = imgHeight;
  const float ratio = static_cast<float>(imgWidth) / static_cast<float>(imgHeight);
  const float screenRatio = static_cast<float>(g.screenW) / static_cast<float>(g.screenH);
  if (imgWidth > g.screenW || imgHeight > g.screenH) {
    // Derive the fitted size from the aspect ratio, then centre with whatever is left over. A size
    // taken from the truncated margin would be up to 2px larger than the decoder's fit, and the
    // page's pixel cache would be rejected on every read.
    if (ratio > screenRatio) {
      g.destWidth = g.screenW;
      g.destHeight = std::min(g.screenH, static_cast<int>(g.screenW / ratio + 0.5f));
      g.y = (g.screenH - g.destHeight) / 2;
    } else {
      g.destHeight = g.screenH;
      g.destWidth = std::min(g.screenW, static_cast<int>(g.screenH * ratio + 0.5f));
      g.x = (g.screenW - g.destWidth) / 2;
    }
  } else {
    g.x = (g.screenW - imgWidth) / 2;
    g.y = (g.screenH - imgHeight) / 2;
  }
  return g;
}

bool fullPageGeomFromCachedSize(const int cachedW, const int cachedH, const int screenW, const int screenH,
                                FullPageGeom& out) {
  // The header holds the fitted on-screen size, not the source size -- so the geometry has to be
  // re-derived from it, and only accepted when the derivation is provably the same one the
  // decode made. Two properties make that possible:
  //
  //  * The fit preserves aspect, and rounding is monotonic, so destWidth > destHeight exactly
  //    when imgWidth > imgHeight -- which is the only thing computeFullPageGeom needs the source
  //    for (its rotate test). A square cache is the one case that loses the answer (a rotated
  //    landscape page can fit to a square), so bail there.
  //  * Feeding the fitted size back through computeFullPageGeom is a fixed point when the cache
  //    belongs to this screen: it already fits, so it comes back unscaled and centred the same
  //    way. A cache fitted to different screen dimensions generally is not.
  //
  // The fixed point alone would also accept a cache that is merely smaller than the screen (a
  // stale one written under a different fit rule would sit centred and undersized forever), so
  // require it to touch a screen edge as well -- i.e. to actually be a fill. A page whose source
  // is smaller than the screen legitimately does not, and simply falls back to the probe.
  if (cachedW == cachedH) return false;

  const FullPageGeom g = computeFullPageGeom(cachedW, cachedH, screenW, screenH);
  if (g.destWidth != cachedW || g.destHeight != cachedH) return false;
  if (cachedW != g.screenW && cachedH != g.screenH) return false;
  out = g;
  return true;
}

PanelGeom computePanelGeom(const int imgWidth, const int imgHeight, int screenW, int screenH, const bool rotatePanels) {
  PanelGeom g;

  // With Rotate Panels enabled, rotate when the crop's aspect does not match the screen. This
  // maximizes readable panel size on the small display; users rotate the physical device to read
  // it. When disabled, fit every crop inside the reader's configured orientation.
  const bool screenIsPortrait = screenH > screenW;
  const bool panelIsLandscape = imgWidth > imgHeight;
  g.rotated = rotatePanels && screenIsPortrait == panelIsLandscape;
  if (g.rotated) {
    std::swap(screenW, screenH);
  }

  // Panel crops always upscale to use as much of the available screen as their aspect allows.
  // Exact dimensions make the decoder bypass its normal upscale-disabled fit-or-shrink logic.
  const float scale = std::min(static_cast<float>(screenW) / imgWidth, static_cast<float>(screenH) / imgHeight);
  g.fitW = std::max(1, static_cast<int>(imgWidth * scale + 0.5f));
  g.fitH = std::max(1, static_cast<int>(imgHeight * scale + 0.5f));
  g.x = (screenW - g.fitW) / 2;
  g.y = (screenH - g.fitH) / 2;
  return g;
}
