#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// Reading of a number written in digits followed by a counter: 6 + 月 -> ろくがつ, 100 + 本 ->
// ひゃっぽん, 20 + 日 -> はつか, 3 + 日目 -> みっかめ, 5 + 万円 -> ごまんえん, 5 + km ->
// ごキロメートル. Counters outside the table return false and the dictionary's reading stands.
namespace CounterReading {

// Parses ASCII or full-width digits (21, ２１) or a kanji number (二十一, 二〇二四, 三千五百).
// False when `digits` is empty, mixes the two, holds another character or exceeds 10^15.
bool parseNumber(std::string_view digits, uint64_t& out);

// Byte length of the kanji number (〇一二三四五六七八九十百千万億兆) at the start of `text`, or 0.
// It may not open with 万, 億 or 兆.
size_t kanjiNumberLength(std::string_view text);

// Byte length of the longest known counter at the start of `text` (a 万/億/兆 multiplier and a
// trailing 目 included), or 0.
size_t matchCounter(std::string_view text);

// A number and the counter after it, as one word. Empty (counterBytes 0) when there is none.
struct CounterSpan {
  size_t numberBytes = 0;  // the kanji number at the start of the text; 0 for one in digits before it
  size_t counterBytes = 0;
  size_t bytes() const { return numberBytes + counterBytes; }
  // Whether the counter is the word where the dictionary matches `dictionaryBytes`. After digits
  // always: 1日中 is 1日, not 日中. After a kanji number only where the dictionary lacks the whole
  // word (十分, 一人).
  bool winsOver(size_t dictionaryBytes) const {
    return counterBytes > 0 && (numberBytes == 0 || bytes() > dictionaryBytes);
  }
};

// The counter at the start of `text` when digits come before it, else a kanji number with its
// counter (八歳) at the start of `text`.
CounterSpan counterSpan(std::string_view text, bool afterDigits);

// Byte length of a leading 万/億/兆/千 multiplier, or 0.
size_t multiplierLength(std::string_view text);

// The reading of the counter after a plain number (本 -> ほん), or nullptr, also for 日 whose
// dictionary entry of that reading is another word. `counter` as matched by matchCounter.
const char* plainReading(std::string_view counter);

// The dictionary headword for a Latin-script unit (km -> キロメートル), or nullptr.
const char* unitWord(std::string_view counter);

// Hiragana reading of `number` + `counter` (as matched by matchCounter). Katakana units keep
// their katakana. Two readings are joined with '・' (1日: ついたち・いちにち).
bool read(uint64_t number, std::string_view counter, std::string& out);

}  // namespace CounterReading
