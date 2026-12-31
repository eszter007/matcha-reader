#pragma once
#include <cstdint>

namespace fake {
inline int64_t now = 1800000000;
inline int64_t estimatePeriod = 0;   // 0: the clock is not an estimate
inline int64_t correctedPeriod = 0;  // 0: no correction measured
inline int64_t clockCorrection = 0;
}  // namespace fake
namespace trustedtime {
inline int64_t trustedNow() { return fake::now; }
inline int64_t estimatePeriod() { return fake::estimatePeriod; }
inline bool clockCorrection(int64_t& deltaSecs, int64_t& period) {
  deltaSecs = fake::clockCorrection;
  period = fake::correctedPeriod;
  return period != 0;
}
}  // namespace trustedtime
