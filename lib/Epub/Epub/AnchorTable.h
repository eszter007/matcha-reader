#pragma once

#include <HalStorage.h>
#include <Serialization.h>

#include <cstdint>
#include <string>
#include <vector>

// The ids in a chapter that links can lead to, in the chapter's cache file: a count, then each id with the place it
// stands for. The place is a page in horizontal text (uint16_t) and a text offset in vertical text (uint32_t).
namespace anchor_table {

// Writes the entries whose place `keeps` accepts. `anchors` holds pairs of an id and its place.
template <typename Anchors, typename Keeps>
void write(HalFile& file, const Anchors& anchors, const Keeps& keeps) {
  uint16_t count = 0;
  for (const auto& [id, place] : anchors) {
    if (keeps(place)) count++;
  }
  serialization::writePod(file, count);
  for (const auto& [id, place] : anchors) {
    if (!keeps(place)) continue;
    serialization::writeString(file, id);
    serialization::writePod(file, place);
  }
}

// Calls `use(id, place)` for each entry of the table at `offset`, until it returns false or the table is cut short.
template <typename Place, typename Use>
void forEach(HalFile& file, const uint32_t offset, const Use& use) {
  uint16_t count = 0;
  if (!file.seek(offset) || !serialization::readPod(file, count)) return;
  std::string id;
  for (uint16_t i = 0; i < count; i++) {
    Place place{};
    if (!serialization::readString(file, id) || !serialization::readPod(file, place) || !use(id, place)) return;
  }
}

// Sets places[i] to `place` where ids[i] is `id`. A place that is already known is not changed. Returns how many are
// still unknown.
template <typename Place, typename Value>
size_t resolve(const std::string& id, const Place place, const std::vector<std::string>& ids,
               std::vector<Value>& places, const Value unknown) {
  size_t left = 0;
  for (size_t i = 0; i < ids.size(); i++) {
    if (places[i] == unknown && id == ids[i]) places[i] = static_cast<Value>(place);
    if (places[i] == unknown) left++;
  }
  return left;
}

}  // namespace anchor_table
