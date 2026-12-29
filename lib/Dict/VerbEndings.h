#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// The grammar in a conjugated word: ず of かからず (かかる), させる and られる of 食べさせられる (食べる).
namespace verbendings {

struct Ending {
  std::string headword;
  std::string definition;
  bool grammar = false;  // from the grammar dictionary, else from the vocabulary one
};

constexpr size_t MAX_ENDINGS = 3;

// The endings of the first `matchBytes` of `text`, a form of `headword`, that a dictionary explains,
// in text order. An ending may run on past the match (ず + に). posFlags: DictIndexRecord::POS_* of the
// headword's entry. Plain た and て are left out. Without heap for a definition the ending is dropped.
std::vector<Ending> find(const std::string& text, size_t matchBytes, const std::string& headword, uint8_t posFlags);

}  // namespace verbendings
