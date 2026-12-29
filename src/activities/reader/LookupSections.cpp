#include "LookupSections.h"

#include <DefinitionParts.h>
#include <DictIndex.h>

#include <algorithm>
#include <cassert>
#include <string_view>

#include "DefinitionTextRenderer.h"
#include "DictSourceNames.h"
#include "KanjiPages.h"

namespace lookupsections {

namespace {

constexpr char kEntrySep[] = DEFINITION_ENTRY_SEPARATOR;
constexpr char kArrow[] = DEFINITION_ALTERNATIVE_ARROW;
constexpr char kGrammarHead[] = DEFINITION_GRAMMAR_HEADING;
constexpr char kGrammarSep[] = "\n\n" DEFINITION_GRAMMAR_HEADING;

size_t countOf(const std::string& text, const std::string_view separator) {
  size_t count = 0;
  for (size_t at = text.find(separator); at != std::string::npos; at = text.find(separator, at + separator.size())) {
    count++;
  }
  return count;
}

// Whether every line of `subset` is a line of `superset`.
bool coveredBy(const std::string& subset, const std::string& superset) {
  size_t lineStart = 0;
  while (lineStart <= subset.size()) {
    const size_t lineEnd = subset.find('\n', lineStart);
    const size_t length = lineEnd == std::string::npos ? subset.size() - lineStart : lineEnd - lineStart;
    if (length > 0) {
      size_t found = superset.find(subset.data() + lineStart, 0, length);
      while (found != std::string::npos && ((found > 0 && superset[found - 1] != '\n') ||
                                            (found + length < superset.size() && superset[found + length] != '\n'))) {
        found = superset.find(subset.data() + lineStart, found + 1, length);
      }
      if (found == std::string::npos) return false;
    }
    if (lineEnd == std::string::npos) break;
    lineStart = lineEnd + 1;
  }
  return true;
}

}  // namespace

EntryRange firstEntry(const std::string& definition) {
  return {0, std::min(definition.find(kEntrySep), definition.size())};
}

bool nextEntry(const std::string& definition, EntryRange& entry) {
  if (entry.end >= definition.size()) return false;
  const size_t start = entry.end + sizeof(kEntrySep) - 1;
  entry = {start, std::min(definition.find(kEntrySep, start), definition.size())};
  return true;
}

void moveToFront(std::string& definition, const EntryRange& entry) {
  if (entry.start == 0) return;
  // [0, at) sep entry -> entry [0, at) sep -> entry sep [0, at).
  const size_t at = entry.start - (sizeof(kEntrySep) - 1);
  const size_t entryLen = entry.end - entry.start;
  std::rotate(definition.begin(), definition.begin() + entry.start, definition.begin() + entry.end);
  std::rotate(definition.begin() + entryLen, definition.begin() + entryLen + at, definition.begin() + entry.end);
}

// DictIndex joins the entries it merges with kEntrySep, and the grammar entry is appended under its
// own "— Grammar: … —" heading; each piece ends with the attribution line its converter wrote
// ("JMdict | Tatoeba"), which is lifted out of the body and shown in the panel footer instead.
void append(std::string& definition, const Word& word, std::vector<LookupSection>& sections) {
  if (definition.empty()) return;
  const size_t firstSection = sections.size();
#ifndef NDEBUG
  assert(coveredBy("1. alpha", "1. alpha\n2. beta"));
  assert(!coveredBy("1. alpha\n3. gamma", "1. alpha\n2. beta"));
#endif

  // Upper bound on the pages: one per separator, plus the first. Duplicates are dropped later, so
  // this over-reserves slightly rather than reallocating while both copies of the text are live.
  sections.reserve(firstSection + 1 + countOf(definition, kEntrySep) + countOf(definition, kGrammarSep) +
                   countOf(definition, kanjipages::kSeparator));

  // Vocab until the grammar separator is crossed. A name or a word only the grammar dictionary has
  // takes the kind the lookup itself resolved.
  const bool onlyGrammar = word.dict == DictIndex::DICT_GRAMMAR;
  StrId kind = word.dict == DictIndex::DICT_NAMES ? StrId::STR_DICT_KIND_NAME
               : onlyGrammar                      ? StrId::STR_DICT_KIND_GRAMMAR
                                                  : StrId::STR_DICT_KIND_VOCAB;
  // The pattern named by the grammar heading, once it is seen.
  std::string grammarHead = onlyGrammar ? word.headword : std::string();
  std::string alternativeHead;  // another headword the text can be, from its arrow line on
  std::string kanjiHead;        // the character of the kanji page being cut
  const StrId kanjiKind = dictsource::kind(DictIndex::DICT_KANJI);  // Kanji, or Hanzi for Chinese
  // Cut at whichever separator comes first, repeatedly.
  size_t pos = 0;
  while (pos <= definition.size()) {
    const size_t entryAt = definition.find(kEntrySep, pos);
    const size_t grammarAt = definition.find(kGrammarSep, pos);
    const size_t kanjiAt = definition.find(kanjipages::kSeparator, pos);
    const size_t cut = std::min({entryAt, grammarAt, kanjiAt});
    const size_t end = cut == std::string::npos ? definition.size() : cut;
    std::string piece = definition.substr(pos, end - pos);

    // The grammar entry opens with its own "— Grammar: <pattern> —" heading. That pattern is
    // what the page is about, so it becomes the panel's headword and leaves the body.
    std::string head;
    // A merged dictionary opens each entry with its source line (U+E001); the arrow follows it.
    static constexpr char kSourceMarker[] = "\xee\x80\x81";
    size_t arrowAt = 0;
    if (piece.compare(0, sizeof(kSourceMarker) - 1, kSourceMarker) == 0) {
      const size_t sourceEnd = piece.find('\n');
      arrowAt = sourceEnd == std::string::npos ? piece.size() : sourceEnd + 1;
    }
    if (kanjipages::takeHeading(piece, head)) {
      // "— Kanji: 学 —": the character is the page's headword, also for its further records.
      kanjiHead = head;
    } else if (kind == kanjiKind) {
      head = kanjiHead;
    } else if (piece.compare(0, sizeof(kGrammarHead) - 1, kGrammarHead) == 0) {
      const size_t lineEnd = piece.find('\n');
      const size_t headEnd = lineEnd == std::string::npos ? piece.size() : lineEnd;
      head = piece.substr(sizeof(kGrammarHead) - 1, headEnd - (sizeof(kGrammarHead) - 1));
      // Trim the closing em dash and the space before it.
      const size_t dash = head.rfind("\xe2\x80\x94");
      if (dash != std::string::npos) head.erase(dash);
      const size_t tailSpace = head.find_last_not_of(" \t");
      head.erase(tailSpace == std::string::npos ? 0 : tailSpace + 1);
      piece.erase(0, lineEnd == std::string::npos ? piece.size() : lineEnd + 1);
      grammarHead = head;
      alternativeHead.clear();
    } else if ((onlyGrammar || kind != StrId::STR_DICT_KIND_GRAMMAR) &&
               piece.compare(arrowAt, sizeof(kArrow) - 1, kArrow) == 0) {
      // Another headword the same text can be (分かつ after 分かる): it names its own page.
      const size_t headAt = arrowAt + sizeof(kArrow) - 1;
      const size_t lineEnd = piece.find('\n', headAt);
      const size_t headEnd = lineEnd == std::string::npos ? piece.size() : lineEnd;
      head = piece.substr(headAt, headEnd - headAt);
      piece.erase(arrowAt, (lineEnd == std::string::npos ? piece.size() : lineEnd + 1) - arrowAt);
      (onlyGrammar ? grammarHead : alternativeHead) = head;
    } else if (kind != StrId::STR_DICT_KIND_GRAMMAR && !alternativeHead.empty()) {
      // A further record of that headword: it keeps the name until the next one or the grammar.
      head = alternativeHead;
    } else if (kind != StrId::STR_DICT_KIND_GRAMMAR && sections.size() > firstSection &&
               !word.retainedPrefixHead.empty()) {
      // Every page after the book's reading is a dictionary entry for the retained prefix.
      head = word.retainedPrefixHead;
    } else if (kind == StrId::STR_DICT_KIND_GRAMMAR) {
      // The heading is written once, but the grammar index can return several entries for that
      // one pattern, separated like any others. They are all about the pattern, so they keep its
      // name in the header rather than falling back to the surface word that was looked up.
      head = grammarHead;
    }

    // The attribution is the last non-empty line; it names the source, so it belongs in the
    // footer rather than dangling under the text.
    std::string label;
    size_t tail = piece.find_last_not_of("\n \t");
    if (tail != std::string::npos) {
      const size_t lineStart = piece.find_last_of('\n', tail);
      const size_t from = lineStart == std::string::npos ? 0 : lineStart + 1;
      const std::string lastLine = piece.substr(from, tail - from + 1);
      if (lastLine.find("JMdict") != std::string::npos || lastLine.find("JMnedict") != std::string::npos ||
          lastLine.find("Tatoeba") != std::string::npos) {
        label = lastLine;
        piece.erase(from);
      }
    }
    if (kind == kanjiKind && label.empty()) label = dictsource::name(DictIndex::DICT_KANJI);
    if (kind == StrId::STR_DICT_KIND_GRAMMAR && label.empty()) label = dictsource::name(DictIndex::DICT_GRAMMAR);
    // Trim the blank lines the cut leaves behind so a page never opens on empty space.
    const size_t last = piece.find_last_not_of("\n \t");
    piece.erase(last == std::string::npos ? 0 : last + 1);
    if (!piece.empty()) {
      DefinitionText::EntryMetadata metadata;
      DefinitionText::extractEntryMetadata(piece, head.empty() ? word.headword : head, metadata);
      if (!metadata.source.empty()) label = std::move(metadata.source);
      if (sections.size() == firstSection) {
        if (word.reading && metadata.reading.empty()) metadata.reading = *word.reading;
        if (word.furigana && metadata.furigana.empty()) metadata.furigana = *word.furigana;
        if (word.grammar && metadata.grammar.empty()) metadata.grammar = *word.grammar;
      }
      DefinitionText::formatEntryBody(piece, kind == StrId::STR_DICT_KIND_GRAMMAR ? head : std::string(),
                                      metadata.grammar, kind == StrId::STR_DICT_KIND_NAME);

      LookupSection section{std::move(piece),
                            std::move(label),
                            std::move(metadata.reading),
                            std::move(metadata.furigana),
                            std::move(metadata.grammar),
                            std::move(head),
                            kind};
      const bool name = kind == StrId::STR_DICT_KIND_NAME;
      bool duplicate = false;
      LookupSection* replaced = nullptr;
      // Only this entry's own pages: an appended word never merges into the ones before it.
      for (size_t i = firstSection; i < sections.size(); i++) {
        LookupSection& other = sections[i];
        // The header grammar left the body, so siblings that differ only in their tags differ here.
        // The same senses under another headword (足りる, 足る) are a page of their own.
        if ((other.text == section.text && other.grammar == section.grammar && other.head == section.head &&
             other.reading == section.reading) ||
            (name && other.kind == kind && coveredBy(section.text, other.text))) {
          duplicate = true;
          break;
        }
        if (name && other.kind == kind && coveredBy(other.text, section.text)) {
          replaced = &other;
          break;
        }
      }

      if (replaced) {
        if (section.label.empty()) section.label = std::move(replaced->label);
        if (section.reading.empty()) section.reading = std::move(replaced->reading);
        if (section.furigana.empty()) section.furigana = std::move(replaced->furigana);
        if (section.grammar.empty()) section.grammar = std::move(replaced->grammar);
        if (section.head.empty()) section.head = std::move(replaced->head);
        *replaced = std::move(section);
      } else if (!duplicate) {
        sections.push_back(std::move(section));
      }
    }

    if (cut == std::string::npos) break;
    if (cut == kanjiAt) {
      kind = kanjiKind;  // kanji pages come last, each under its own heading
      alternativeHead.clear();
      pos = cut + 2;
      if (definition.find('\n', pos) == std::string::npos) break;
    } else if (cut == grammarAt) {
      kind = StrId::STR_DICT_KIND_GRAMMAR;  // everything from here on is the grammar entry
      // Keep the "— Grammar: <headword> —" heading with the grammar text it introduces.
      pos = cut + 2;  // step over the blank line, not the heading
      const size_t headingEnd = definition.find('\n', pos);
      if (headingEnd == std::string::npos) break;
    } else {
      pos = cut + sizeof(kEntrySep) - 1;
    }
  }
  // Free the merged copy: the pieces own the text now.
  if (sections.size() > firstSection) {
    definition.clear();
    definition.shrink_to_fit();
  }
}

void bestMatchesFirst(std::vector<LookupSection>& sections, const std::vector<verbendings::Ending>& endings,
                      const std::string& grammarHeadword) {
  size_t to = 1;
  const auto moveUp = [&sections, &to](const std::string& headword, const bool grammarOnly) {
    if (headword.empty() || to >= sections.size()) return;
    const auto at = std::find_if(sections.begin() + to, sections.end(), [&](const LookupSection& section) {
      return section.head == headword && (!grammarOnly || section.kind == StrId::STR_DICT_KIND_GRAMMAR);
    });
    if (at == sections.end()) return;
    std::rotate(sections.begin() + to, at, at + 1);
    to++;
  };
  for (const auto& ending : endings) moveUp(ending.headword, false);
  moveUp(grammarHeadword, true);
}

}  // namespace lookupsections
