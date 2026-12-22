#pragma once

// True when a directory listing from openNextFile() ended because a file handle could not be allocated,
// not at the directory's end: what it listed is not the whole directory. The simulator's HAL has no such
// check and never reports one; the firmware must have it.
template <typename Dir>
bool listingCutShort(const Dir& dir) {
#if defined(ESP_PLATFORM) && !defined(SIMULATOR)
  return dir.listingFailed();
#else
  if constexpr (requires { dir.listingFailed(); }) {
    return dir.listingFailed();
  } else {
    return false;
  }
#endif
}

// True when the listing ended on a card read error. Apart from listingCutShort(), because a folder can be
// damaged for good: only a caller that must not act on a partial list asks for it.
template <typename Dir>
bool listingHitReadError(const Dir& dir) {
#if defined(ESP_PLATFORM) && !defined(SIMULATOR)
  return dir.listingReadError();
#else
  if constexpr (requires { dir.listingReadError(); }) {
    return dir.listingReadError();
  } else {
    return false;
  }
#endif
}
