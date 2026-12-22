#pragma once

#include <string>
#include <utility>

#include "../../FakeReader.h"

class GfxRenderer;

class ImageBlock {
 public:
  enum class WarmResult { AlreadyWarm, Warmed, Cancelled, Failed };
  ImageBlock(std::string path, const std::string&, int16_t, int16_t) : path(std::move(path)) {}
  const std::string& getImagePath() const { return path; }
  void setRotated(bool, int16_t) {}
  bool needsFramebufferLoanToDecode() const { return fake.needsLoan && !fake.cached.count(path); }
  static bool consumeDeferredDecode() {
    const bool was = fake.deferred;
    fake.deferred = false;
    return was;
  }
  static bool renderHadDecodeFailure() { return fake.decodeFailed; }
  static void releaseRenderCache() { ++fake.cacheReleases; }
  static void fitWithin(int, int, int&, int&) {}
  WarmResult warmCache(GfxRenderer&, bool (*shouldCancel)(const void*), const void* ctx, bool = false) const {
    if (fake.cached.count(path)) return WarmResult::AlreadyWarm;
    fake.warmed.push_back(path);
    if (fake.onWarm) fake.onWarm();
    if (shouldCancel(ctx)) return WarmResult::Cancelled;
    if (fake.broken.count(path)) return WarmResult::Failed;
    fake.cached.insert(path);
    return WarmResult::Warmed;
  }

 private:
  std::string path;
};
