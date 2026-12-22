#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <string>

// Books whose cover job ran to completion this session without a thumbnail. RAM only: nothing
// persists, so each of them gets another job after the next boot. Loop task only.
class CoverJobHistory {
 public:
  void record(const std::string& path, const bool hasThumb, const bool coverKnownAbsent) {
    if (hasThumb) return forget(path);
    Entry* entry = find(path);
    if (!entry) {
      entry = &entries[next];
      next = (next + 1) % SLOTS;
    }
    *entry = Entry{hashOf(path), coverKnownAbsent ? Outcome::NoCover : Outcome::Failed};
  }

  // For a new file at the same path, which can have the cover the old one lacked.
  void forget(const std::string& path) {
    if (Entry* entry = find(path)) *entry = Entry{};
  }

  // No thumbnail and no permanent verdict (a protected book missing its key, a decode that did not fit).
  bool failed(const std::string& path) const {
    const Entry* entry = find(path);
    return entry && entry->outcome == Outcome::Failed;
  }
  // The book declares no cover, or one this build can never convert.
  bool coverless(const std::string& path) const {
    const Entry* entry = find(path);
    return entry && entry->outcome == Outcome::NoCover;
  }

 private:
  enum class Outcome : uint8_t { None, Failed, NoCover };
  struct Entry {
    uint32_t hash = 0;
    Outcome outcome = Outcome::None;
  };
  static constexpr size_t SLOTS = 16;

  static uint32_t hashOf(const std::string& path) { return static_cast<uint32_t>(std::hash<std::string>{}(path)); }
  const Entry* find(const std::string& path) const {
    const uint32_t hash = hashOf(path);
    const Entry* const entry = std::find_if(std::begin(entries), std::end(entries), [hash](const Entry& candidate) {
      return candidate.outcome != Outcome::None && candidate.hash == hash;
    });
    return entry == std::end(entries) ? nullptr : entry;
  }
  Entry* find(const std::string& path) {
    return const_cast<Entry*>(static_cast<const CoverJobHistory*>(this)->find(path));
  }

  Entry entries[SLOTS];
  size_t next = 0;
};
