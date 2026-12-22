#pragma once

#include <cstdint>
#include <string>
#include <string_view>

class Page;
struct VerticalPage;

// The opening text of the next page, handed to a lookup on this one: a word split by the page turn can
// still be found, and a sentence it cut off can be finished when the word is saved for sentence mining.
// The idle page scan and the lookup panel must build the same lookup text, or the panel does not find
// the scan's cache.
namespace lookuptail {

// Characters taken for sentence mining (about one long sentence).
constexpr int MINING_CHARS = 120;

// Space for both texts, before the next page is loaded.
void reserve(std::string& lookup, std::string* mining);

// A letter or digit of a word that is written with spaces.
constexpr bool isAsciiWord(const unsigned char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

// Appends a word, after a space if it and the text before it are both ASCII words.
void appendWord(std::string_view word, std::string& out);

// Finishes the sentence of `word` with the start of the next page. `after` is what follows the word on this page;
// `midWord`: the page ends inside a hyphenated word.
void appendNextPage(std::string_view next, bool midWord, std::string_view word, std::string& after);

// Mining text for the StarDict word picker, a space between all words: it only serves books that
// are not Japanese.
std::string spacedWords(const Page& next);

// Appends the lookup text, and the longer mining text, flattened as WordSelectionScan flattens a page: a
// space only between two ASCII words.
void append(const Page& next, std::string& lookup, std::string& mining);
// The same for a vertical page, up to the end of its first paragraph, whose index is returned. `mining`
// may be null.
uint32_t append(const VerticalPage& next, std::string& lookup, std::string* mining);

}  // namespace lookuptail
