#pragma once

class GfxRenderer;

// Registers the built-in fonts and their fallbacks with the renderer, then starts the SD card fonts,
// which stand in for them. Runs once at boot, after the display is up.
void setupFonts(GfxRenderer& renderer);
