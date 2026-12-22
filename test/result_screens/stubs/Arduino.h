#pragma once

extern unsigned long testNowMs;
inline unsigned long millis() { return testNowMs; }
