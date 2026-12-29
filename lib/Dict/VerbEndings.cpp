#include "VerbEndings.h"

#include <Utf8.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <string_view>

#include "DefinitionParts.h"
#include "DictIndex.h"

namespace verbendings {

namespace {

constexpr size_t kKana = 3;  // UTF-8 bytes per kana
constexpr size_t kMaxWindowChars = 8;
// Below this the panel has no room to add an ending, so its SD reads would be for nothing.
constexpr size_t MIN_BLOCK = 8 * 1024;

struct Form {
  const char* text;
  const char* headword;
};

// Forms of the auxiliaries (keep in step with the rules in Deinflector.cpp), and the headword that explains each. A
// longer form comes before its own beginning. Text that is no such form is skipped, so homographs (かない "wife") never
// match.
constexpr Form kForms[] = {
    {"ずして", "ずして"}, {"ずに", "ずに"},     {"ず", "ず"},         {"ざる", "ず"},       {"ぬ", "ぬ"},
    {"ないで", "ないで"}, {"なくて", "なくて"}, {"なきゃ", "なきゃ"}, {"なさい", "なさい"}, {"ない", "ない"},
    {"なかっ", "ない"},   {"なけれ", "ない"},   {"なく", "ない"},     {"なさ", "ない"},     {"ません", "ません"},
    {"ませ", "ます"},     {"まし", "ます"},     {"ます", "ます"},     {"たがる", "たがる"}, {"たがっ", "たがる"},
    {"たがり", "たがる"}, {"たがら", "たがる"}, {"たい", "たい"},     {"たく", "たい"},     {"たかっ", "たい"},
    {"たけれ", "たい"},   {"たら", "たら"},     {"たり", "たり"},     {"だら", "たら"},     {"だり", "たり"},
    {"れば", "ば"},       {"られる", "られる"}, {"られ", "られる"},   {"れる", "れる"},     {"れ", "れる"},
    {"させる", "させる"}, {"させ", "させる"},   {"せる", "せる"},     {"せ", "せる"},       {"ば", "ば"},
    {"よう", "よう"},     {"まい", "まい"},     {"そう", "そう"},     {"ながら", "ながら"}, {"つつ", "つつ"},
};

bool startsWith(const std::string_view text, const std::string_view prefix) {
  return text.substr(0, prefix.size()) == prefix;
}

// The helper verbs after て. Taken whole: くれる has no れる, しまい no まい in it.
constexpr Form kHelpers[] = {
    {"くれ", "くれる"},   {"しまう", "しまう"}, {"しまい", "しまう"}, {"しまっ", "しまう"},
    {"しまわ", "しまう"}, {"しまえ", "しまう"}, {"もら", "もらう"},
};

const Form* helperAt(const std::string_view text) {
  const auto* found = std::find_if(std::begin(kHelpers), std::end(kHelpers),
                                   [text](const Form& helper) { return startsWith(text, helper.text); });
  return found == std::end(kHelpers) ? nullptr : found;
}

bool startsWithOneOf(const std::string_view text, const std::string_view kana) {
  const size_t at = text.size() < kKana ? std::string_view::npos : kana.find(text.substr(0, kKana));
  return at != std::string_view::npos && at % kKana == 0;
}

// Whether the た, だ or て at the end of a match and the kana after it are one ending: 話したい, but not
// 話したいくつか; 食べたら, but not 食べたらしい; 食べても, but not 食べてもう.
bool joinsMatchEnd(const std::string_view tail) {
  const std::string_view after = tail.substr(std::min(tail.size(), 2 * kKana));
  size_t at = 0;
  const std::string next(after.substr(0, kKana));
  const uint32_t cp = next.size() < kKana ? 0 : utf8DecodeAt(next, at);
  if (startsWith(tail, "たい")) {
    return !utf8IsHiragana(cp) || startsWithOneOf(after, "とのなでかんわよねけがしだもこっぞぜは");
  }
  if (startsWith(tail, "ても")) return !startsWithOneOf(after, "うらのっ");
  if (startsWith(tail, "たら") || startsWith(tail, "だら")) {
    return !startsWith(after, "しい") && !startsWith(after, "しく") && !startsWith(after, "しき");
  }
  return (startsWith(tail, "たり") || startsWith(tail, "だり")) &&
         (utf8IsKanji(cp) || startsWithOneOf(after, "しす、"));
}

// Where the ending starts in the text after a word the dictionary lists as it stands: まい on a verb
// (行くまい), or an auxiliary on a noun that is also a verb's stem (笑いながら, 勉強しながら). npos: none.
size_t endingAfterWord(const std::string& word, const std::string_view tail, const uint8_t posFlags) {
  constexpr uint8_t kVerb = DictIndexRecord::POS_V1 | DictIndexRecord::POS_V5 | DictIndexRecord::POS_VK;
  if ((posFlags & kVerb) != 0 || word == "する") return startsWith(tail, "まい") ? 0 : std::string_view::npos;
  static constexpr const char* kAfterStem[] = {"ながら", "つつ",   "たい", "たかっ",
                                               "たくな", "たくて", "たが", "なさい"};
  const auto afterStem = [](const std::string_view text) {
    return std::any_of(std::begin(kAfterStem), std::end(kAfterStem),
                       [text](const char* form) { return startsWith(text, form); });
  };
  size_t next = 0;
  if (word.empty() || !utf8IsKanji(utf8DecodeAt(word, next))) return std::string_view::npos;
  if (startsWith(tail, "し") && afterStem(tail.substr(kKana))) return kKana;
  const std::string_view last = std::string_view(word).substr(word.size() - std::min(word.size(), kKana));
  const bool stem = word.size() > kKana ? startsWithOneOf(last, "いきぎしじちにびみりえけげせぜてでねへべめれ")
                                        : startsWithOneOf(last, "見寝出着得似煮来");
  return stem && afterStem(tail) ? 0 : std::string_view::npos;
}

// A negative in ず that the dictionary lists as a word (知らず, 思わず, 絶えず). The kana before ず must be
// in the あ or え row, which leaves out 必ず, and the word starts with a kanji, which leaves out おかず.
bool isNegativeWord(const std::string& word) {
  size_t next = 0;
  if (word.size() < 3 * kKana || !utf8IsKanji(utf8DecodeAt(word, next)) ||
      word.compare(word.size() - kKana, kKana, "ず") != 0)
    return false;
  return startsWithOneOf(std::string_view(word).substr(word.size() - 2 * kKana),
                         "かがさただなはばまやらわえけげせぜてでねへべめれ");
}

// Reduces a merged definition to its entry for an auxiliary or a particle. False when it has none. The
// other entries are words that only sound the same (ず "imprisonment", たい "womb").
bool keepAuxiliaryEntry(std::string& definition) {
  static constexpr std::string_view kSeparator = DEFINITION_ENTRY_SEPARATOR;
  size_t noteStart = std::string::npos;
  size_t noteEnd = 0;
  for (size_t start = 0; start < definition.size();) {
    const size_t end = std::min(definition.find(kSeparator, start), definition.size());
    const std::string_view entry(definition.data() + start, end - start);
    const std::string_view tags = entry.substr(0, entry.find("\xe2\x80\xa2"));  // • opens the first sense
    if (tags.find("[archaic]") == std::string_view::npos) {
      if (tags.find("[aux") != std::string_view::npos || tags.find("[particle]") != std::string_view::npos) {
        definition.erase(end);
        definition.erase(0, start);
        return true;
      }
      // ずに and ません are tagged as an expression and a suffix; JMdict's note names the stem they follow.
      if (noteStart == std::string::npos && entry.find("stem of a verb") != std::string_view::npos) {
        noteStart = start;
        noteEnd = end;
      }
    }
    start = end + kSeparator.size();
  }
  if (noteStart == std::string::npos) return false;
  definition.erase(noteEnd);
  definition.erase(0, noteStart);
  return true;
}

bool lookUp(const char* headword, const bool vocabulary, Ending& out) {
  DictEntry entry;
  if (DictIndex::lookupInFile(headword, DictIndex::grammarIdxPath(), DictIndex::grammarDatPath(), entry)) {
    out.grammar = true;
  } else if (vocabulary &&
             DictIndex::lookupInFile(headword, DictIndex::vocabIdxPath(), DictIndex::vocabDatPath(), entry,
                                     /*needDefinition=*/true, DictIndexRecord::NO_READINGS) &&
             keepAuxiliaryEntry(entry.definition)) {
    out.grammar = false;
  } else {
    return false;
  }
  out.headword = std::move(entry.headword);
  out.definition = std::move(entry.definition);
  // The other entries' room goes back: up to three endings are held at once.
  if (DictIndex::fitsInHeap(out.definition.size())) out.definition.shrink_to_fit();
  return true;
}

// The kana between the stem shared with the dictionary form and the ending: ら of かからず (かかる). An
// ichidan verb has none (食べず).
size_t conjugationKana(const std::string_view tail, const size_t shared, const uint8_t posFlags) {
  constexpr uint8_t kClasses = DictIndexRecord::POS_V1 | DictIndexRecord::POS_V5 | DictIndexRecord::POS_VS |
                               DictIndexRecord::POS_VK | DictIndexRecord::POS_ADJ_I | DictIndexRecord::POS_OTHER;
  if ((posFlags & kClasses) == 0 || (posFlags & DictIndexRecord::POS_V1) != 0) return 0;
  if ((posFlags & DictIndexRecord::POS_VK) != 0 && shared > 0) return 0;  // 来ない
  if ((posFlags & DictIndexRecord::POS_ADJ_I) != 0) {
    return startsWith(tail, "く") || startsWith(tail, "か") || startsWith(tail, "け") ? kKana : 0;
  }
  // する is させる in the causative; a godan verb in す is 話 + さ + せる.
  if ((posFlags & DictIndexRecord::POS_V5) == 0 && startsWith(tail, "させ")) return 0;
  return kKana;
}

}  // namespace

std::vector<Ending> find(const std::string& text, size_t matchBytes, const std::string& headword,
                         const uint8_t posFlags) {
  std::vector<Ending> endings;
  // An extra to the word's own entry: left out before its small strings could fail on a full heap.
  if (!DictIndex::fitsInHeap(MIN_BLOCK)) return endings;
  matchBytes = std::min(matchBytes, text.size());
  size_t shared = 0;
  while (shared < matchBytes && shared < headword.size()) {
    const size_t next = shared + utf8CharLength(static_cast<unsigned char>(text[shared]));
    if (next > matchBytes || text.compare(shared, next - shared, headword, shared, next - shared) != 0) break;
    shared = next;
  }
  // お出しする is 出す: no stem at the start to cut at.
  if (shared == 0 && headword != "する" && headword != "くる") return endings;

  size_t at = matchBytes;
  if (shared == headword.size() && isNegativeWord(headword)) {
    at = shared - kKana;  // also where the match runs on (知らずして)
  } else if (shared == matchBytes && matchBytes == headword.size()) {
    const size_t offset = endingAfterWord(headword, std::string_view(text).substr(at), posFlags);
    if (offset == std::string_view::npos) return endings;
    at += offset;
  } else {
    at = shared + conjugationKana(std::string_view(text).substr(shared), shared, posFlags);
  }
  // A match that is the bare stem (食べ, 書き, 読め) has its ending after it.
  const bool bareStem = at >= matchBytes;
  size_t end = bareStem ? at + 1 : matchBytes;
  while (at < text.size() && at < end && endings.size() < MAX_ENDINGS) {
    const std::string_view tail = std::string_view(text).substr(at);
    // Past the match a short pattern counts only where it clearly goes on: the り after 食べた may open
    // the next word.
    const auto reachesTooFar = [&](const size_t bytes) {
      return !bareStem && at + bytes > matchBytes && bytes < 3 * kKana && !startsWith(tail, "ず") &&
             !joinsMatchEnd(tail);
    };
    const auto add = [&](const char* word, const bool vocabulary) {
      for (const Ending& known : endings) {
        if (known.headword == word) return true;
      }
      Ending ending;
      if (word == headword || !DictIndex::fitsInHeap(MIN_BLOCK) || !lookUp(word, vocabulary, ending)) return false;
      if (endings.empty()) endings.reserve(MAX_ENDINGS);
      endings.push_back(std::move(ending));
      return true;
    };

    size_t used = 0;
    if ((startsWith(tail, "て") || startsWith(tail, "で")) && helperAt(tail.substr(kKana)) != nullptr) {
      at += kKana;
      continue;
    }
    if (const Form* helper = helperAt(tail)) {
      add(helper->headword, /*vocabulary=*/true);
      at += std::strlen(helper->text);
      continue;
    }
    // Any pattern the grammar dictionary has (なければならない), longest first.
    size_t ends[kMaxWindowChars];
    size_t chars = 0;
    for (size_t end = 0; chars < kMaxWindowChars && end < tail.size();) {
      end += utf8CharLength(static_cast<unsigned char>(tail[end]));
      if (end > tail.size()) break;
      ends[chars++] = end;
    }
    for (; chars >= 2 && used == 0; chars--) {
      const size_t bytes = ends[chars - 1];
      char window[kMaxWindowChars * 4 + 1];
      if (reachesTooFar(bytes)) continue;
      std::memcpy(window, tail.data(), bytes);
      window[bytes] = '\0';
      if (add(window, /*vocabulary=*/false)) used = bytes;
    }
    for (const Form& form : kForms) {
      if (used > 0) break;
      const std::string_view shape(form.text);
      if (startsWith(tail, shape) && !reachesTooFar(shape.size()) && add(form.headword, /*vocabulary=*/true)) {
        used = shape.size();
      }
    }
    at += used > 0 ? used : utf8CharLength(static_cast<unsigned char>(tail[0]));
    // After a bare stem the ending may go on with a negative: 書きたくない.
    const std::string_view rest = std::string_view(text).substr(std::min(at, text.size()));
    if (bareStem && used > 0 && startsWith(tail, "たく") &&
        (startsWith(rest, "ない") || startsWith(rest, "なかっ") || startsWith(rest, "なけれ"))) {
      end = at + 1;
    }
  }
  return endings;
}

}  // namespace verbendings
