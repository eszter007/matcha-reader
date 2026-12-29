#pragma once

#include <I18n.h>
#include <VerbEndings.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// One definition page of a word lookup: a single source's entry, cut out of the merged definition.
struct LookupSection {
  std::string text;
  std::string label;  // the attribution line the entry ended with, for the panel's footer
  std::string reading;
  std::string furigana;
  std::string grammar;
  // Headword of the page when it is not the word that was looked up: the grammar index answers with
  // a pattern of its own (なんて for a lookup of なんて言う).
  std::string head;
  // Which index answered: several can answer one lookup, so the panel names it. A StrId, because
  // these are UI words and not the dictionaries' own titles.
  StrId kind = StrId::STR_DICT_KIND_VOCAB;
};

namespace lookupsections {

// What the lookup already knows about the definition it hands over.
struct Word {
  const std::string& headword;
  uint8_t dict;  // DictIndex::DICT_* slot of the first entry
  // Header fields of the first entry, already taken out of the text. Null when they are still in it.
  const std::string* reading;
  const std::string* furigana;
  const std::string* grammar;
  // Headword of the dictionary entries kept under a book-annotated name (東京 of 東京太郎), or empty.
  const std::string& retainedPrefixHead;
};

// Cuts `definition` into one page per source and appends them to `sections`. Pages are merged or
// dropped as duplicates only among the ones this call adds. The merged text is freed once cut; both
// copies are live until then. This does not check the heap: a caller that can do without the pages
// checks first that twice the size fits.
void append(std::string& definition, const Word& word, std::vector<LookupSection>& sections);

// The entries of a merged definition, in order: [start, end) without the separators.
struct EntryRange {
  size_t start;
  size_t end;
};
EntryRange firstEntry(const std::string& definition);
// Moves `entry` on to the next one; false after the last.
bool nextEntry(const std::string& definition, EntryRange& entry);
// Moves an entry to the front in place: an entry can run to 16 KB, and a copy is an unguarded
// allocation on a fragmented heap.
void moveToFront(std::string& definition, const EntryRange& entry);

// The best vocabulary entry stays first. The best entry of each verb ending and of the grammar pattern
// (empty: none) follow it, then all the others in their order.
void bestMatchesFirst(std::vector<LookupSection>& sections, const std::vector<verbendings::Ending>& endings,
                      const std::string& grammarHeadword);

}  // namespace lookupsections
