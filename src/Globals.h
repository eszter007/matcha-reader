#pragma once

class GfxRenderer;
class MappedInputManager;

// Defined in main.cpp. For the boot, sleep and main loop code only: activities get both passed in.
extern GfxRenderer renderer;
extern MappedInputManager mappedInputManager;
