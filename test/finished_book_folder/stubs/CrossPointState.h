#pragma once

#include <string>

struct FakeAppState {
  std::string openEpubPath;
  int saves = 0;
  void saveToFile() { ++saves; }
};
inline FakeAppState APP_STATE;
