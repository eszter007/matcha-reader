#pragma once

// Writes a small dictionary in the converter's format: dictionaries/jp/<base>.idx and .dat.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "DictIndex.h"

struct TestDictEntry {
  const char* headword;
  uint8_t priority;
  uint8_t posFlags;
  const char* definition;
};

inline void writeU32(std::string& out, uint32_t v) {
  for (int b = 0; b < 4; b++) out.push_back(static_cast<char>((v >> (8 * b)) & 0xFF));
}

// Records keep their given order within a headword, as the converter writes them.
inline void buildDictionary(const std::filesystem::path& dir, std::vector<TestDictEntry> recs,
                            const std::string& base = "vocab") {
  std::stable_sort(recs.begin(), recs.end(), [](const TestDictEntry& a, const TestDictEntry& b) {
    return std::strcmp(a.headword, b.headword) < 0;
  });
  std::string idx, dat;
  for (const TestDictEntry& r : recs) {
    char hw[DictIndexRecord::HEADWORD_SIZE] = {};
    std::memcpy(hw, r.headword, std::strlen(r.headword));
    idx.append(hw, sizeof(hw));
    writeU32(idx, static_cast<uint32_t>(dat.size()));
    const size_t len = std::strlen(r.definition);
    idx.push_back(static_cast<char>(len & 0xFF));
    idx.push_back(static_cast<char>((len >> 8) & 0xFF));
    idx.push_back(static_cast<char>(r.priority));
    idx.push_back(static_cast<char>(r.posFlags));
    dat += r.definition;
  }
  std::filesystem::create_directories(dir / "dictionaries" / "jp");
  const auto write = [&dir](const std::string& name, const std::string& bytes) {
    std::FILE* f = std::fopen((dir / "dictionaries" / "jp" / name).string().c_str(), "wb");
    ASSERT_NE(f, nullptr);
    ASSERT_EQ(std::fwrite(bytes.data(), 1, bytes.size(), f), bytes.size());
    std::fclose(f);
  };
  write(base + ".idx", idx);
  write(base + ".dat", dat);
}
