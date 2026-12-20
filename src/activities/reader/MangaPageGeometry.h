#pragma once

// Where a manga page or panel crop goes on the screen. Pure math without renderer access, shared by
// the render path and the prefetch worker, so a warmed pixel cache has exactly the dimensions the
// later render expects.

// Geometry of a full-page image on the (possibly temporarily rotated) screen.
struct FullPageGeom {
  int x = 0, y = 0;
  int destWidth = 0, destHeight = 0;
  int screenW = 0, screenH = 0;
  bool rotated = false;
  int savedOrientation = 0;  // GfxRenderer::Orientation of the caller, restored after use
};

// Fits the page into the screen. Rotation is just a screen-dim swap here, which matches what
// setOrientation((o+3)%4) does to getScreenWidth/Height. savedOrientation is left at 0.
FullPageGeom computeFullPageGeom(int imgWidth, int imgHeight, int screenW, int screenH);

// Recovers the geometry from the size stored in a pixel cache. False when that size cannot be
// proven to be this screen's fit.
bool fullPageGeomFromCachedSize(int cachedW, int cachedH, int screenW, int screenH, FullPageGeom& out);

// Geometry of a zoomed panel on the configured or temporarily rotated screen.
struct PanelGeom {
  int x = 0, y = 0;
  int fitW = 0, fitH = 0;
  bool rotated = false;
  int savedOrientation = 0;
};

// Scales the crop to fill the screen, with the same contract as computeFullPageGeom.
PanelGeom computePanelGeom(int imgWidth, int imgHeight, int screenW, int screenH, bool rotatePanels);
