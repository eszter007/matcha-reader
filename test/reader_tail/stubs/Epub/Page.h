#pragma once

#include "FakeReader.h"

class GfxRenderer;

struct Page {
  int index = 0;
  void render(GfxRenderer&, int, int, int, bool) const { fake.scanned.push_back(index); }
};
