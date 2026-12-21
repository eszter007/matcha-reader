#include "CssParser.h"

#include <Arduino.h>
#include <AsciiText.h>
#include <Logging.h>
#include <Memory.h>
#include <VectorFontSupport.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <string_view>
#include <type_traits>

#include "../BookFontMap.h"
#include "../ReaderFontScale.h"

namespace {

// Stack-allocated string buffer to avoid heap reallocations during parsing
// Provides string-like interface with fixed capacity
struct StackBuffer {
  static constexpr size_t CAPACITY = 1024;
  char data[CAPACITY];
  size_t len = 0;

  void push_back(char c) {
    if (len < CAPACITY - 1) {
      data[len++] = c;
    }
  }

  void clear() { len = 0; }
  bool empty() const { return len == 0; }
  size_t size() const { return len; }

  // Get string view of current content (zero-copy)
  std::string_view view() const { return std::string_view(data, len); }
  operator std::string_view() const noexcept { return view(); }
};

// Buffer size for reading CSS files
constexpr size_t READ_BUFFER_SIZE = 512;

// Maximum number of CSS rules to store in the selector map
// Prevents unbounded memory growth from pathological CSS files
constexpr size_t MAX_RULES = 1500;
// Ceilings for the flat pools, not up-front allocations: each doubles from a small start
// (4KB) and stops here, so a typical book never grows past a few KB.
//
// 32KB is a deliberate ceiling, not a guess at what fits. Two reasons it does not go higher
// even though this fork's compound keys ("blockquote>p", ".callout p") run longer than bare
// tag/class ones: the pool is ONE contiguous block, and a framebuffer-sized contiguous demand
// is exactly what this device cannot reliably satisfy mid-session; and hitting a cap yields
// Limit, which is a permanent design bound and stays cacheable, where a failed larger
// allocation yields OutOfMemory, which is transient and suppresses the cache write. Capping
// lower converts "this book is bigger than we store" into a stable, cached, partially-styled
// result instead of a re-parse on every open.
constexpr size_t SELECTOR_POOL_CAP = 32 * 1024;
// Deduplicated style bodies. At RULE_FIXED_BYTES each this bounds them to about 22KB,
// which is what makes a per-rule body affordable at all: 1500 undeduplicated bodies
// would be ~132KB, well past the ceiling this whole parser exists to respect.
constexpr size_t MAX_UNIQUE_STYLES = 256;
// Rules the CACHE FILE may hold. Deliberately larger than MAX_RULES, which bounds the rule map held
// in RAM: the cache lives on the SD card and is read back FILTERED -- loadFromCache() keeps only the
// selectors a chapter's classes use, and collectVerticalStyles() streams the file for vertical-block
// rules. Capping the FILE at the RAM figure truncates in file order, so whether a book's styling
// survives depends on where it sits in its stylesheet: the EBPAJ template runs past 1500 rules, and
// everything after that point was absent from every book built on it.
constexpr size_t MAX_CACHED_RULES = 4000;

// Headroom for one selector-map insertion. Cache loads are streamed, so requiring enough
// contiguous heap for the entire book-wide rule table rejects safe chapter-filtered loads.
constexpr size_t MIN_MAX_ALLOC_FOR_CSS_RULE = 4 * 1024;

// Maximum length for a single selector string
// Prevents parsing of extremely long or malformed selectors
constexpr size_t MAX_SELECTOR_LENGTH = 256;

// Serialized rule-record framing. ONE definition, shared by the writer and all three readers
// (validateCache skips records, loadFromCache bounds-checks them, collectVerticalStyles
// streams them): the counts drifting apart is how a cache format silently mis-parses.
// Bump CSS_CACHE_VERSION whenever any of these change. See writeRuleRecord.
constexpr size_t CSS_LEADING_ENUM_BYTES = 5;   // textAlign, fontStyle, fontWeight, decoration, direction
constexpr size_t CSS_LENGTH_FIELD_COUNT = 14;  // CssLength members written, in order
// display, verticalAlign, border, emphasis, variant, listType, inkMode, pageBreaks, textFlags,
// then the four per-side border specs
constexpr size_t CSS_TRAILING_ENUM_BYTES = 15;  // + font-family key (2)
constexpr size_t RULE_FIXED_BYTES = CSS_LEADING_ENUM_BYTES +
                                    CSS_LENGTH_FIELD_COUNT * (sizeof(float) + sizeof(uint8_t)) +
                                    CSS_TRAILING_ENUM_BYTES + sizeof(uint32_t);
static_assert(RULE_FIXED_BYTES == 94, "CSS v29 rule framing must stay in sync with writeRuleRecord");

constexpr char asciiToLower(const char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

// The stylesheet path an @import target names, relative to the importing sheet at `from`, with
// "." and ".." segments resolved -- the normalised form the stylesheet table stores.
std::string resolveImportPath(const std::string& from, std::string_view target) {
  // %XX escapes decoded, as Epub.cpp decodes a chapter's stylesheet links before normalising them.
  std::string decoded;
  decoded.reserve(target.size());
  const auto hex = [](const char c) {
    return c >= '0' && c <= '9'   ? c - '0'
           : c >= 'a' && c <= 'f' ? c - 'a' + 10
           : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                  : -1;
  };
  for (size_t i = 0; i < target.size(); ++i) {
    if (target[i] == '%' && i + 2 < target.size() && hex(target[i + 1]) >= 0 && hex(target[i + 2]) >= 0) {
      decoded.push_back(static_cast<char>(hex(target[i + 1]) * 16 + hex(target[i + 2])));
      i += 2;
    } else {
      decoded.push_back(target[i]);
    }
  }
  target = decoded;
  std::string joined;
  if (!target.empty() && target.front() == '/') {
    joined.assign(target.substr(1));
  } else {
    const size_t slash = from.rfind('/');
    joined = slash == std::string::npos ? std::string() : from.substr(0, slash + 1);
    joined.append(target);
  }
  std::string out;
  size_t start = 0;
  while (start <= joined.size()) {
    size_t end = joined.find('/', start);
    if (end == std::string::npos) end = joined.size();
    const std::string_view seg(joined.data() + start, end - start);
    if (seg == "..") {
      const size_t cut = out.rfind('/');
      out.erase(cut == std::string::npos ? 0 : cut);
    } else if (!seg.empty() && seg != ".") {
      if (!out.empty()) out.push_back('/');
      out.append(seg);
    }
    start = end + 1;
  }
  return out;
}

// True for an `@font-face` prelude (any spacing and case).
bool startsWithFontFace(std::string_view prelude) {
  while (!prelude.empty() && isAsciiWhitespace(prelude.front())) prelude.remove_prefix(1);
  constexpr std::string_view KEYWORD = "font-face";
  return prelude.size() >= KEYWORD.size() &&
         std::equal(KEYWORD.begin(), KEYWORD.end(), prelude.begin(),
                    [](const char a, const char b) { return a == asciiToLower(b); });
}

// The URL of an `@import` prelude (`import "a.css"`, `import url(a.css) screen`), or empty.
std::string_view importTarget(std::string_view prelude) {
  if (prelude.size() < 6 || !std::equal(prelude.begin(), prelude.begin() + 6, "import",
                                        [](const char a, const char b) { return asciiToLower(a) == b; })) {
    return {};
  }
  prelude.remove_prefix(6);
  const size_t quote = prelude.find_first_of("\"'");
  const size_t url = prelude.find("url(");
  if (url != std::string_view::npos && (quote == std::string_view::npos || url < quote)) {
    std::string_view inner = prelude.substr(url + 4);
    inner = inner.substr(0, inner.find(')'));
    while (!inner.empty() && (isAsciiWhitespace(inner.front()) || inner.front() == '"' || inner.front() == '\'')) {
      inner.remove_prefix(1);
    }
    while (!inner.empty() && (isAsciiWhitespace(inner.back()) || inner.back() == '"' || inner.back() == '\'')) {
      inner.remove_suffix(1);
    }
    return inner;
  }
  if (quote == std::string_view::npos) return {};
  const size_t close = prelude.find(prelude[quote], quote + 1);
  return close == std::string_view::npos ? std::string_view{} : prelude.substr(quote + 1, close - quote - 1);
}

// Case-insensitive equality on ASCII. lowercaseKeyword MUST already be
// lowercase; CSS keywords are ASCII by spec so byte-wise tolower is safe.
constexpr bool iequalsAscii(std::string_view value, std::string_view lowercaseKeyword) {
  return std::equal(value.begin(), value.end(), lowercaseKeyword.begin(), lowercaseKeyword.end(),
                    [](char a, char b) { return asciiToLower(a) == b; });
}

// Walk s and invoke fn(token) for each non-empty run between delimiters.
// Tokens are boundary-trimmed and yielded as string_views into s; no
// allocation. Runs of consecutive delimiters coalesce — no empty tokens are
// emitted. `isDelimiter` is invoked once per character.
template <typename Pred, typename F>
void forEachDelimitedToken(std::string_view s, Pred isDelimiter, F&& fn) {
  size_t start = 0;
  for (size_t i = 0; i <= s.size(); ++i) {
    if (i == s.size() || isDelimiter(s[i])) {
      const std::string_view trimmed = trimAsciiWhitespace(s.substr(start, i - start));
      if (!trimmed.empty()) {
        fn(trimmed);
      }
      start = i + 1;
    }
  }
}

// FNV-1a per Fowler/Noll/Vo, sized to match size_t on the target. The firmware
// runs on a 32-bit core where size_t is 32 bits, so naively using the 64-bit
// constants would silently truncate FNV_PRIME to a non-prime and wreck hash
// distribution. The selection below picks the canonical 32- or 64-bit
// constants at compile time so the same source works in a 64-bit host
// simulator. `fnv1aMix` is the per-byte mix step; callers apply any
// byte-level transform (e.g. asciiToLower) first.
static_assert(sizeof(size_t) == 4 || sizeof(size_t) == 8, "FNV constants are only defined for 32- or 64-bit size_t");
constexpr size_t FNV_OFFSET_BASIS =
    sizeof(size_t) == 8 ? static_cast<size_t>(14695981039346656037ULL) : static_cast<size_t>(2166136261U);
constexpr size_t FNV_PRIME =
    sizeof(size_t) == 8 ? static_cast<size_t>(1099511628211ULL) : static_cast<size_t>(16777619U);

constexpr size_t fnv1aMix(size_t hash, unsigned char byte) { return (hash ^ byte) * FNV_PRIME; }

// Parse the entirety of s as a number into `out`. Accepts an optional leading
// '+' (which std::from_chars rejects by spec) so callers can pass CSS-style
// signed numbers without manual trimming. Returns false on empty input, a
// non-numeric suffix, or any from_chars error.
template <typename T>
bool tryParseNumber(std::string_view s, T& out) {
  const char* begin = s.data();
  const char* end = s.data() + s.size();
  if (begin < end && *begin == '+') ++begin;
  const auto r = std::from_chars(begin, end, out);
  return r.ec == std::errc{} && r.ptr == end;
}

// Collect up to 4 whitespace-separated tokens for a CSS edge-value shorthand
// (margin, padding, and the border-* family). Returns the number of tokens
// written; extras are silently dropped. Callers apply the 1/2/3/4-value
// fallback rule using the returned count.
size_t collectEdgeValueTokens(std::string_view s, std::string_view (&out)[4]) {
  size_t count = 0;
  forEachDelimitedToken(s, isAsciiWhitespace, [&](std::string_view tok) {
    if (count < 4) out[count++] = tok;
  });
  return count;
}

// True when the token is a bare number with no unit suffix ("1.4", "2"). tryInterpretLength()
// resolves an absent unit to Pixels, which is right for every property that takes a length --
// line-height is the one property whose unitless form means a MULTIPLE of the font size, so it
// has to be told apart afterwards. Looking at the last character is enough: every unit this
// parser understands (em, rem, pt, px, %) ends in something that is not a digit or a dot.
constexpr bool isUnitlessNumber(std::string_view v) {
  v = trimAsciiWhitespace(v);
  return !v.empty() && ((v.back() >= '0' && v.back() <= '9') || v.back() == '.');
}

std::string_view stripTrailingImportant(std::string_view value) {
  constexpr std::string_view IMPORTANT = "!important";

  while (!value.empty() && isAsciiWhitespace(value.back())) {
    value.remove_suffix(1);
  }

  if (value.size() < IMPORTANT.size()) {
    return value;
  }

  const size_t suffixPos = value.size() - IMPORTANT.size();
  if (!iequalsAscii(value.substr(suffixPos), IMPORTANT)) {
    return value;
  }

  value.remove_suffix(IMPORTANT.size());
  while (!value.empty() && isAsciiWhitespace(value.back())) {
    value.remove_suffix(1);
  }
  return value;
}

// page-break-* / break-* values. Everything that means "start a new page" on a single-column
// reader collapses to Always: the spread keywords (left/right/recto/verso) cannot be honoured as
// spreads here, and forcing the break is much closer to the author's intent than ignoring it.
// `avoid-page` is the break-* spelling of `avoid`.
//
// Anything else -- auto, inherit, the column/region keywords (avoid-column, column, region) --
// returns Auto, which never overwrites an existing value and never sets the defined bit. A
// property we cannot honour must stay absent rather than be cached as an assertion.
constexpr CssPageBreak interpretPageBreak(const std::string_view value) {
  if (iequalsAscii(value, "always") || iequalsAscii(value, "page") || iequalsAscii(value, "left") ||
      iequalsAscii(value, "right") || iequalsAscii(value, "recto") || iequalsAscii(value, "verso")) {
    return CssPageBreak::Always;
  }
  if (iequalsAscii(value, "avoid") || iequalsAscii(value, "avoid-page")) {
    return CssPageBreak::Avoid;
  }
  return CssPageBreak::Auto;
}

// --- colour -> luma ---------------------------------------------------------------------------
//
// Rec.601 luma as integers: (77R + 151G + 28B) >> 8 approximates 0.299R + 0.587G + 0.114B to
// within one 8-bit step, with no float and no table lookup. Deliberately NOT the gamma-decoded
// WCAG relative luminance, which needs a pow() per channel: the only question ever asked of the
// result is which of two colours is lighter (resolveInkMode), and both measures agree on that
// for the near-neutral greys books actually use for panels.
constexpr uint8_t lumaOfRgb(const uint32_t r, const uint32_t g, const uint32_t b) {
  return static_cast<uint8_t>((77u * r + 151u * g + 28u * b) >> 8);
}
constexpr uint8_t lumaOfHex(const uint32_t hex) {
  return lumaOfRgb((hex >> 16) & 0xFFu, (hex >> 8) & 0xFFu, hex & 0xFFu);
}

// The CSS named colours EPUB stylesheets realistically use, reduced to luma at COMPILE time: the
// table is 8 bytes per entry in flash and no RGB triple exists at runtime.
struct NamedColorLuma {
  const char* name;
  uint8_t luma;
};
constexpr NamedColorLuma NAMED_COLORS[] = {
    {"black", lumaOfHex(0x000000)},      {"white", lumaOfHex(0xFFFFFF)},       {"silver", lumaOfHex(0xC0C0C0)},
    {"gray", lumaOfHex(0x808080)},       {"grey", lumaOfHex(0x808080)},        {"darkgray", lumaOfHex(0xA9A9A9)},
    {"darkgrey", lumaOfHex(0xA9A9A9)},   {"lightgray", lumaOfHex(0xD3D3D3)},   {"lightgrey", lumaOfHex(0xD3D3D3)},
    {"dimgray", lumaOfHex(0x696969)},    {"dimgrey", lumaOfHex(0x696969)},     {"slategray", lumaOfHex(0x708090)},
    {"slategrey", lumaOfHex(0x708090)},  {"gainsboro", lumaOfHex(0xDCDCDC)},   {"whitesmoke", lumaOfHex(0xF5F5F5)},
    {"ghostwhite", lumaOfHex(0xF8F8FF)}, {"snow", lumaOfHex(0xFFFAFA)},        {"ivory", lumaOfHex(0xFFFFF0)},
    {"beige", lumaOfHex(0xF5F5DC)},      {"linen", lumaOfHex(0xFAF0E6)},       {"red", lumaOfHex(0xFF0000)},
    {"darkred", lumaOfHex(0x8B0000)},    {"crimson", lumaOfHex(0xDC143C)},     {"maroon", lumaOfHex(0x800000)},
    {"orange", lumaOfHex(0xFFA500)},     {"orangered", lumaOfHex(0xFF4500)},   {"gold", lumaOfHex(0xFFD700)},
    {"yellow", lumaOfHex(0xFFFF00)},     {"lightyellow", lumaOfHex(0xFFFFE0)}, {"olive", lumaOfHex(0x808000)},
    {"khaki", lumaOfHex(0xF0E68C)},      {"tan", lumaOfHex(0xD2B48C)},         {"brown", lumaOfHex(0xA52A2A)},
    {"green", lumaOfHex(0x008000)},      {"darkgreen", lumaOfHex(0x006400)},   {"lime", lumaOfHex(0x00FF00)},
    {"lightgreen", lumaOfHex(0x90EE90)}, {"teal", lumaOfHex(0x008080)},        {"cyan", lumaOfHex(0x00FFFF)},
    {"aqua", lumaOfHex(0x00FFFF)},       {"blue", lumaOfHex(0x0000FF)},        {"darkblue", lumaOfHex(0x00008B)},
    {"navy", lumaOfHex(0x000080)},       {"lightblue", lumaOfHex(0xADD8E6)},   {"steelblue", lumaOfHex(0x4682B4)},
    {"royalblue", lumaOfHex(0x4169E1)},  {"purple", lumaOfHex(0x800080)},      {"indigo", lumaOfHex(0x4B0082)},
    {"violet", lumaOfHex(0xEE82EE)},     {"magenta", lumaOfHex(0xFF00FF)},     {"fuchsia", lumaOfHex(0xFF00FF)},
    {"pink", lumaOfHex(0xFFC0CB)},
};

constexpr int hexDigitValue(const char c) {
  if (c >= '0' && c <= '9') return c - '0';
  const char lower = asciiToLower(c);
  if (lower >= 'a' && lower <= 'f') return lower - 'a' + 10;
  return -1;
}

// s is the body after '#'. Accepts 3/4/6/8 digits; the 4- and 8-digit forms carry alpha, which is
// dropped (a 1-bit panel has nothing to blend against).
bool tryParseHexColorLuma(const std::string_view s, uint8_t& lumaOut) {
  if (s.size() != 3 && s.size() != 4 && s.size() != 6 && s.size() != 8) return false;
  int digits[8];
  for (size_t i = 0; i < s.size(); ++i) {
    digits[i] = hexDigitValue(s[i]);
    if (digits[i] < 0) return false;
  }
  if (s.size() <= 4) {
    // Shorthand: each digit is doubled, #abc == #aabbcc, i.e. value * 17.
    lumaOut = lumaOfRgb(digits[0] * 17, digits[1] * 17, digits[2] * 17);
  } else {
    lumaOut = lumaOfRgb(digits[0] * 16 + digits[1], digits[2] * 16 + digits[3], digits[4] * 16 + digits[5]);
  }
  return true;
}

// rgb()/rgba(), with integer or percentage channels and either comma or space separators.
bool tryParseRgbFunctionLuma(const std::string_view s, uint8_t& lumaOut) {
  const size_t open = s.find('(');
  if (open == std::string_view::npos || s.empty() || s.back() != ')') return false;
  const std::string_view fn = trimAsciiWhitespace(s.substr(0, open));
  if (!iequalsAscii(fn, "rgb") && !iequalsAscii(fn, "rgba")) return false;

  const std::string_view args = s.substr(open + 1, s.size() - open - 2);
  uint32_t channels[3] = {0, 0, 0};
  size_t count = 0;
  bool malformed = false;
  forEachDelimitedToken(
      args, [](const char c) { return c == ',' || c == '/' || isAsciiWhitespace(c); },
      [&](std::string_view token) {
        if (malformed || count >= 3) return;  // 4th token is alpha; ignored
        float channelValue = 0.0f;
        if (token.back() == '%') {
          if (!tryParseNumber(token.substr(0, token.size() - 1), channelValue)) {
            malformed = true;
            return;
          }
          channelValue = channelValue * 255.0f / 100.0f;
        } else if (!tryParseNumber(token, channelValue)) {
          malformed = true;
          return;
        }
        channels[count++] = static_cast<uint32_t>(std::clamp(channelValue, 0.0f, 255.0f));
      });
  if (malformed || count < 3) return false;
  lumaOut = lumaOfRgb(channels[0], channels[1], channels[2]);
  return true;
}

// Parse a CSS colour to luma (0 = black, 255 = white). Anything unrecognised -- `transparent`,
// `inherit`, `currentColor`, hsl(), a var() reference -- returns false, and the caller leaves the
// property UNSET rather than guessing. Never persist a guess: an ink mode is stored in the CSS
// cache and would then be believed forever.
bool tryParseColorLuma(std::string_view val, uint8_t& lumaOut) {
  val = trimAsciiWhitespace(stripTrailingImportant(val));
  if (val.empty()) return false;
  if (val.front() == '#') return tryParseHexColorLuma(val.substr(1), lumaOut);
  if (val.find('(') != std::string_view::npos) return tryParseRgbFunctionLuma(val, lumaOut);
  for (const auto& [name, luma] : NAMED_COLORS) {
    if (iequalsAscii(val, name)) {
      lumaOut = luma;
      return true;
    }
  }
  return false;
}

// The `background` shorthand carries the colour among image/position/repeat keywords; take the
// first token that parses as one.
bool tryParseBackgroundShorthandLuma(const std::string_view val, uint8_t& lumaOut) {
  bool found = false;
  forEachDelimitedToken(stripTrailingImportant(val), isAsciiWhitespace, [&](const std::string_view token) {
    if (!found && tryParseColorLuma(token, lumaOut)) found = true;
  });
  return found;
}

}  // anonymous namespace

// --- flat pool storage -------------------------------------------------------------------
//
// entries_ stays sorted by stored selector, so every lookup is a binary search and every
// insert is a memmove. Selectors are stored ASCII-lowercased once, at insert time, which is
// what makes matching case-insensitive without folding on every comparison.

int CssParser::compareEntryToPieces(const SelectorEntry& entry, const std::string_view* pieces,
                                    const size_t count) const {
  const char* stored = selectorPool_.get() + entry.offset;
  size_t index = 0;
  for (size_t p = 0; p < count; ++p) {
    for (const char c : pieces[p]) {
      if (index == entry.length) return -1;  // stored key is a prefix of the probe
      const auto storedByte = static_cast<unsigned char>(stored[index]);
      const auto probeByte = static_cast<unsigned char>(asciiToLower(c));
      if (storedByte != probeByte) return storedByte < probeByte ? -1 : 1;
      ++index;
    }
  }
  return index == entry.length ? 0 : 1;
}

size_t CssParser::lowerBound(const std::string_view* pieces, const size_t count, bool& exact) const {
  size_t low = 0;
  size_t high = entryCount_;
  while (low < high) {
    const size_t middle = low + (high - low) / 2;
    if (compareEntryToPieces(entries_[middle], pieces, count) < 0) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  exact = low < entryCount_ && compareEntryToPieces(entries_[low], pieces, count) == 0;
  return low;
}

const CssStyle* CssParser::findStyle(const std::string_view* pieces, const size_t count) const {
  bool exact = false;
  const size_t index = lowerBound(pieces, count, exact);
  return exact ? &styleRef(entries_[index].styleIndex) : nullptr;
}

std::string_view CssParser::selectorAt(const size_t index) const {
  const SelectorEntry& entry = entries_[index];
  return {selectorPool_.get() + entry.offset, entry.length};
}

const CssStyle& CssParser::styleAt(const size_t index) const { return styleRef(entries_[index].styleIndex); }

CssParser::PoolResult CssParser::ensureEntryCapacity(const size_t needed) {
  if (needed <= entryCapacity_) return PoolResult::Ready;
  if (needed > MAX_RULES) return PoolResult::Limit;

  size_t capacity = entryCapacity_ ? entryCapacity_ * 2u : 128u;
  while (capacity < needed) capacity *= 2u;
  capacity = std::min(capacity, MAX_RULES);
  auto grown = makeUniqueNoThrow<SelectorEntry[]>(capacity);
  if (!grown) {
    LOG_ERR("CSS", "OOM: selector index (%zu entries)", capacity);
    return PoolResult::OutOfMemory;
  }
  if (entryCount_ > 0) memcpy(grown.get(), entries_.get(), entryCount_ * sizeof(SelectorEntry));
  entries_ = std::move(grown);
  entryCapacity_ = static_cast<uint16_t>(capacity);
  return PoolResult::Ready;
}

CssParser::PoolResult CssParser::ensureSelectorPoolCapacity(const size_t needed) {
  if (needed <= selectorPoolCapacity_) return PoolResult::Ready;
  if (needed > SELECTOR_POOL_CAP) return PoolResult::Limit;

  size_t capacity = selectorPoolCapacity_ ? selectorPoolCapacity_ * 2u : 4096u;
  while (capacity < needed) capacity *= 2u;
  capacity = std::min(capacity, SELECTOR_POOL_CAP);
  auto grown = makeUniqueNoThrow<char[]>(capacity);
  if (!grown) {
    LOG_ERR("CSS", "OOM: selector pool (%zu bytes)", capacity);
    return PoolResult::OutOfMemory;
  }
  if (selectorPoolSize_ > 0) memcpy(grown.get(), selectorPool_.get(), selectorPoolSize_);
  selectorPool_ = std::move(grown);
  selectorPoolCapacity_ = static_cast<uint32_t>(capacity);
  return PoolResult::Ready;
}

CssParser::PoolResult CssParser::ensureStyleCapacity(const size_t needed) {
  static_assert(STYLE_CHUNK * STYLE_CHUNK_COUNT == MAX_UNIQUE_STYLES, "style chunks must cover the style cap");
  if (needed <= styleCapacity_) return PoolResult::Ready;
  if (needed > MAX_UNIQUE_STYLES) return PoolResult::Limit;

  // The hash array is 4 bytes a style: sized for the cap once, so it never grows or copies.
  if (!styleHashes_) {
    styleHashes_ = makeUniqueNoThrow<uint32_t[]>(MAX_UNIQUE_STYLES);
    if (!styleHashes_) {
      LOG_ERR("CSS", "OOM: style hashes (%zu entries)", MAX_UNIQUE_STYLES);
      return PoolResult::OutOfMemory;
    }
  }
  while (styleCapacity_ < needed) {
    auto& chunk = styleChunks_[styleCapacity_ / STYLE_CHUNK];
    chunk = makeUniqueNoThrow<CssStyle[]>(STYLE_CHUNK);
    if (!chunk) {
      LOG_ERR("CSS", "OOM: style pool chunk (%zu styles)", STYLE_CHUNK);
      return PoolResult::OutOfMemory;
    }
    styleCapacity_ = static_cast<uint16_t>(styleCapacity_ + STYLE_CHUNK);
  }
  return PoolResult::Ready;
}

CssParser::PoolResult CssParser::internStyle(const CssStyle& style, uint16_t& indexOut) {
  uint8_t wire[RULE_FIXED_BYTES];
  encodeStyleWire(style, wire);
  uint32_t hash = FNV_OFFSET_BASIS;
  for (const uint8_t byte : wire) hash = static_cast<uint32_t>(fnv1aMix(hash, byte));

  // Hash first: re-encoding every stored style on each intern would make this quadratic in
  // the byte count, and a template's repeated blocks collide on the hash exactly when they
  // are the ones worth comparing.
  for (uint16_t i = 0; i < styleCount_; ++i) {
    if (styleHashes_[i] != hash) continue;
    uint8_t existingWire[RULE_FIXED_BYTES];
    encodeStyleWire(styleRef(i), existingWire);
    if (memcmp(existingWire, wire, RULE_FIXED_BYTES) == 0) {
      indexOut = i;
      return PoolResult::Ready;
    }
  }

  const PoolResult capacityResult = ensureStyleCapacity(static_cast<size_t>(styleCount_) + 1);
  if (capacityResult != PoolResult::Ready) return capacityResult;
  styleRef(styleCount_) = style;
  styleHashes_[styleCount_] = hash;
  indexOut = styleCount_++;
  return PoolResult::Ready;
}

CssParser::RuleInsertResult CssParser::insertOrMerge(const std::string_view selector, const CssStyle& style) {
  bool exact = false;
  const size_t position = lowerBound(&selector, 1, exact);
  if (exact) {
    const uint16_t currentStyleIndex = entries_[position].styleIndex;
    CssStyle merged = styleRef(currentStyleIndex);
    merged.applyOver(style);

    // Rewriting the body in place is only safe while this entry is its sole owner; a
    // deduplicated body is shared, so the merge has to land on its own index.
    bool styleIsShared = false;
    for (uint16_t i = 0; i < entryCount_; ++i) {
      if (i != position && entries_[i].styleIndex == currentStyleIndex) {
        styleIsShared = true;
        break;
      }
    }
    if (!styleIsShared) {
      styleRef(currentStyleIndex) = merged;
      uint8_t wire[RULE_FIXED_BYTES];
      encodeStyleWire(merged, wire);
      uint32_t hash = FNV_OFFSET_BASIS;
      for (const uint8_t byte : wire) hash = static_cast<uint32_t>(fnv1aMix(hash, byte));
      styleHashes_[currentStyleIndex] = hash;
      return RuleInsertResult::Merged;
    }

    uint16_t styleIndex = 0;
    const PoolResult result = internStyle(merged, styleIndex);
    if (result == PoolResult::Limit) return RuleInsertResult::Limit;
    if (result == PoolResult::OutOfMemory) return RuleInsertResult::OutOfMemory;
    entries_[position].styleIndex = styleIndex;
    return RuleInsertResult::Merged;
  }

  const PoolResult entryResult = ensureEntryCapacity(static_cast<size_t>(entryCount_) + 1);
  if (entryResult == PoolResult::Limit) return RuleInsertResult::Limit;
  if (entryResult == PoolResult::OutOfMemory) return RuleInsertResult::OutOfMemory;

  const size_t requiredSelectorBytes = static_cast<size_t>(selectorPoolSize_) + selector.size();
  const PoolResult selectorResult = ensureSelectorPoolCapacity(requiredSelectorBytes);
  if (selectorResult == PoolResult::Limit) return RuleInsertResult::Limit;
  if (selectorResult == PoolResult::OutOfMemory) return RuleInsertResult::OutOfMemory;

  uint16_t styleIndex = 0;
  const PoolResult styleResult = internStyle(style, styleIndex);
  if (styleResult == PoolResult::Limit) return RuleInsertResult::Limit;
  if (styleResult == PoolResult::OutOfMemory) return RuleInsertResult::OutOfMemory;

  const uint32_t selectorOffset = selectorPoolSize_;
  char* destination = selectorPool_.get() + selectorOffset;
  for (const char c : selector) *destination++ = asciiToLower(c);
  selectorPoolSize_ = static_cast<uint32_t>(requiredSelectorBytes);

  SelectorEntry* entries = entries_.get();
  memmove(entries + position + 1, entries + position, (entryCount_ - position) * sizeof(SelectorEntry));
  entries[position] = {selectorOffset, styleIndex, static_cast<uint16_t>(selector.size())};
  ++entryCount_;
  return RuleInsertResult::Inserted;
}

// Property value interpreters

CssTextAlign CssParser::interpretAlignment(std::string_view val) {
  val = trimAsciiWhitespace(val);

  if (iequalsAscii(val, "left") || iequalsAscii(val, "start")) return CssTextAlign::Left;
  if (iequalsAscii(val, "right") || iequalsAscii(val, "end")) return CssTextAlign::Right;
  if (iequalsAscii(val, "center")) return CssTextAlign::Center;
  if (iequalsAscii(val, "justify")) return CssTextAlign::Justify;

  return CssTextAlign::Left;
}

CssFontStyle CssParser::interpretFontStyle(std::string_view val) {
  val = trimAsciiWhitespace(val);

  if (iequalsAscii(val, "inherit")) return CssFontStyle::Inherit;
  if (iequalsAscii(val, "italic") || iequalsAscii(val, "oblique")) return CssFontStyle::Italic;
  return CssFontStyle::Normal;
}

CssFontWeight CssParser::interpretFontWeight(std::string_view val) {
  val = trimAsciiWhitespace(val);

  if (iequalsAscii(val, "inherit")) return CssFontWeight::Inherit;
  // Named values
  if (iequalsAscii(val, "bold") || iequalsAscii(val, "bolder")) return CssFontWeight::Bold;
  if (iequalsAscii(val, "normal") || iequalsAscii(val, "lighter")) return CssFontWeight::Normal;

  // Numeric values: 100-900
  // CSS spec: 400 = normal, 700 = bold
  // We use: 0-400 = normal, 700+ = bold, 500-600 = normal (conservative)
  long numericWeight = 0;
  if (tryParseNumber(val, numericWeight)) {
    return numericWeight >= 700 ? CssFontWeight::Bold : CssFontWeight::Normal;
  }
  return CssFontWeight::Normal;
}

CssTextDecoration CssParser::interpretDecoration(std::string_view val) {
  // text-decoration can have multiple space-separated values. Compare whole tokens
  // so malformed values like "notunderline" do not accidentally enable a line.
  CssTextDecoration result = CssTextDecoration::None;
  bool explicitNone = false;
  forEachDelimitedToken(val, isAsciiWhitespace, [&](const std::string_view token) {
    if (iequalsAscii(token, "none")) {
      explicitNone = true;
    } else if (iequalsAscii(token, "underline")) {
      result = result | CssTextDecoration::Underline;
    } else if (iequalsAscii(token, "line-through")) {
      result = result | CssTextDecoration::LineThrough;
    }
  });
  return explicitNone ? CssTextDecoration::None : result;
}

CssTextEmphasis CssParser::interpretTextEmphasis(std::string_view val) {
  // Value is fill + shape in either order ("filled sesame", "open dot", ...).
  // "none" wins outright; a missing fill keyword means filled per the CSS spec.
  //
  // Tokenised rather than substring-matched: "double-circle" contains "circle", so a contains()
  // approach only works if the longer keyword is tested first -- an ordering dependency that is
  // easy to break. Whole-token comparison removes it.
  bool none = false, open = false;
  CssTextEmphasis shape = CssTextEmphasis::FilledSesame;
  bool haveShape = false;
  forEachDelimitedToken(val, isAsciiWhitespace, [&](const std::string_view token) {
    if (iequalsAscii(token, "none")) {
      none = true;
    } else if (iequalsAscii(token, "open")) {
      open = true;
    } else if (iequalsAscii(token, "sesame")) {
      shape = CssTextEmphasis::FilledSesame;
      haveShape = true;
    } else if (iequalsAscii(token, "double-circle")) {
      shape = CssTextEmphasis::FilledDoubleCircle;
      haveShape = true;
    } else if (iequalsAscii(token, "circle")) {
      shape = CssTextEmphasis::FilledCircle;
      haveShape = true;
    } else if (iequalsAscii(token, "triangle")) {
      shape = CssTextEmphasis::FilledTriangle;
      haveShape = true;
    } else if (iequalsAscii(token, "dot")) {
      shape = CssTextEmphasis::FilledDot;
      haveShape = true;
    }
  });
  if (none) return CssTextEmphasis::None;
  // Bare "filled"/"open" (or a string mark we don't support): default shape. The JP bouten
  // convention is the sesame dot, which is also what EBPAJ books use.
  if (!haveShape) shape = CssTextEmphasis::FilledSesame;
  if (!open) return shape;
  switch (shape) {
    case CssTextEmphasis::FilledDoubleCircle:
      return CssTextEmphasis::OpenDoubleCircle;
    case CssTextEmphasis::FilledCircle:
      return CssTextEmphasis::OpenCircle;
    case CssTextEmphasis::FilledTriangle:
      return CssTextEmphasis::OpenTriangle;
    case CssTextEmphasis::FilledDot:
      return CssTextEmphasis::OpenDot;
    default:
      return CssTextEmphasis::OpenSesame;
  }
}

CssListStyleType CssParser::interpretListStyleType(std::string_view val) {
  // Whole-keyword comparison, not substring: a @counter-style name containing "circle" is not
  // list-style-type: circle, and the ordered families are matched by their real CSS names.
  CssListStyleType result = CssListStyleType::Disc;
  forEachDelimitedToken(val, isAsciiWhitespace, [&](const std::string_view token) {
    if (iequalsAscii(token, "none")) {
      result = CssListStyleType::NoMarker;
    } else if (iequalsAscii(token, "square")) {
      result = CssListStyleType::Square;
    } else if (iequalsAscii(token, "circle")) {
      result = CssListStyleType::Circle;
    } else if (iequalsAscii(token, "disc")) {
      result = CssListStyleType::Disc;
    } else if (iequalsAscii(token, "cjk-decimal")) {
      result = CssListStyleType::CjkDecimal;
    } else if (iequalsAscii(token, "cjk-ideographic")) {
      result = CssListStyleType::CjkIdeographic;
    } else if (iequalsAscii(token, "japanese-informal")) {
      result = CssListStyleType::JapaneseInformal;
    } else if (iequalsAscii(token, "japanese-formal")) {
      result = CssListStyleType::JapaneseFormal;
    } else if (iequalsAscii(token, "hiragana")) {
      result = CssListStyleType::Hiragana;
    } else if (iequalsAscii(token, "katakana")) {
      result = CssListStyleType::Katakana;
    } else if (iequalsAscii(token, "hiragana-iroha")) {
      result = CssListStyleType::HiraganaIroha;
    } else if (iequalsAscii(token, "katakana-iroha")) {
      result = CssListStyleType::KatakanaIroha;
    } else if (iequalsAscii(token, "lower-alpha") || iequalsAscii(token, "lower-latin")) {
      result = CssListStyleType::LowerAlpha;
    } else if (iequalsAscii(token, "upper-alpha") || iequalsAscii(token, "upper-latin")) {
      result = CssListStyleType::UpperAlpha;
    } else if (iequalsAscii(token, "lower-roman")) {
      result = CssListStyleType::LowerRoman;
    } else if (iequalsAscii(token, "upper-roman")) {
      result = CssListStyleType::UpperRoman;
    } else if (iequalsAscii(token, "decimal") || iequalsAscii(token, "decimal-leading-zero") ||
               iequalsAscii(token, "lower-greek")) {
      // The built-in fonts have no Greek letters: lower-greek counts in numbers.
      result = CssListStyleType::Decimal;
    }
  });
  return result;
}

CssLength CssParser::interpretMargin(std::string_view val) {
  if (iequalsAscii(trimAsciiWhitespace(val), "auto")) return CssLength{0.0f, CssUnit::Auto};
  return interpretLength(val);
}

CssLength CssParser::interpretLength(std::string_view val) {
  CssLength result;
  tryInterpretLength(val, result);
  return result;
}

bool CssParser::tryInterpretLength(std::string_view val, CssLength& out) {
  val = trimAsciiWhitespace(val);
  if (val.empty()) {
    out = CssLength{};
    return false;
  }

  size_t unitStart = val.size();
  for (size_t i = 0; i < val.size(); ++i) {
    const char c = val[i];
    if (!std::isdigit(c) && c != '.' && c != '-' && c != '+') {
      unitStart = i;
      break;
    }
  }

  float numericValue;
  if (!tryParseNumber(val.substr(0, unitStart), numericValue)) {
    out = CssLength{};
    return false;  // No number parsed (e.g. auto, inherit, initial)
  }

  const std::string_view unitPart = val.substr(unitStart);
  auto unit = CssUnit::Pixels;
  if (iequalsAscii(unitPart, "em")) {
    unit = CssUnit::Em;
  } else if (iequalsAscii(unitPart, "rem")) {
    unit = CssUnit::Rem;
  } else if (iequalsAscii(unitPart, "pt")) {
    unit = CssUnit::Points;
  } else if (unitPart == "%") {
    unit = CssUnit::Percent;
  }

  out = CssLength{numericValue, unit};
  return true;
}

CssBorderLineStyle borderLineStyleFrom(const std::string_view value) {
  CssBorderLineStyle result = CssBorderLineStyle::Solid;
  forEachDelimitedToken(value, isAsciiWhitespace, [&result](const std::string_view token) {
    if (iequalsAscii(token, "dotted")) {
      result = CssBorderLineStyle::Dotted;
    } else if (iequalsAscii(token, "dashed")) {
      result = CssBorderLineStyle::Dashed;
    } else if (iequalsAscii(token, "double")) {
      result = CssBorderLineStyle::Double;
    }
  });
  return result;
}

uint8_t borderLineWidthFrom(const std::string_view value) {
  uint8_t result = 1;
  forEachDelimitedToken(value, isAsciiWhitespace, [&result](const std::string_view token) {
    size_t numericEnd = 0;
    while (numericEnd < token.size() && (std::isdigit(token[numericEnd]) || token[numericEnd] == '.' ||
                                         token[numericEnd] == '+' || token[numericEnd] == '-')) {
      ++numericEnd;
    }
    float width = 0.0f;
    if (numericEnd == 0 || !tryParseNumber(token.substr(0, numericEnd), width) || !(width > 0.0f)) return;
    const int rounded = static_cast<int>(std::lround(width));
    result = static_cast<uint8_t>(std::clamp(rounded, 1, 4));
  });
  return result;
}

// Declaration parsing

void CssParser::parseDeclarationIntoStyle(std::string_view decl, CssStyle& style, InkColors& ink) {
  const size_t colonPos = decl.find(':');
  if (colonPos == std::string_view::npos || colonPos == 0) return;

  const std::string_view name = trimAsciiWhitespace(decl.substr(0, colonPos));
  std::string_view value = trimAsciiWhitespace(decl.substr(colonPos + 1));

  if (name.empty() || value.empty()) return;

  value = stripTrailingImportant(value);

  if (iequalsAscii(name, "text-align")) {
    style.textAlign = interpretAlignment(value);
    style.defined.textAlign = 1;
  } else if (iequalsAscii(name, "font-style")) {
    style.fontStyle = interpretFontStyle(value);
    style.defined.fontStyle = 1;
  } else if (iequalsAscii(name, "font-weight")) {
    style.fontWeight = interpretFontWeight(value);
    style.defined.fontWeight = 1;
  } else if (iequalsAscii(name, "text-decoration") || iequalsAscii(name, "text-decoration-line")) {
    style.textDecoration = interpretDecoration(value);
    style.defined.textDecoration = 1;
  } else if (iequalsAscii(name, "text-indent")) {
    style.textIndent = interpretLength(value);
    style.defined.textIndent = 1;
  } else if (iequalsAscii(name, "text-emphasis-style") || iequalsAscii(name, "text-emphasis") ||
             iequalsAscii(name, "-epub-text-emphasis-style") || iequalsAscii(name, "-webkit-text-emphasis-style") ||
             iequalsAscii(name, "-epub-text-emphasis") || iequalsAscii(name, "-webkit-text-emphasis")) {
    style.textEmphasis = interpretTextEmphasis(value);
    style.defined.textEmphasis = 1;
  } else if (iequalsAscii(name, "font-size")) {
    // Stored as a raw length; the em base is the reader's own font size, resolved at layout
    // time (cssBlockFontId). Absolute units are normalised into em multiples of the CSS
    // initial size (16px / 12pt) so one scale factor covers every unit downstream.
    // stripTrailingImportant matters here: "4em !important" would otherwise leave "em
    // !important" as the unit and fall back to pixels.
    const std::string_view sizeValue = stripTrailingImportant(value);
    CssLength len;
    if (tryInterpretLength(sizeValue, len)) {
      style.fontSize = len;
      style.defined.fontSize = 1;
    } else {
      // Keywords. Ratios follow the CSS absolute-size scale; smaller/larger are the
      // relative-size steps applied to the parent (approximated as the reader size).
      float em = 0.0f;
      if (iequalsAscii(sizeValue, "xx-small")) {
        em = 0.6f;
      } else if (iequalsAscii(sizeValue, "x-small")) {
        em = 0.75f;
      } else if (iequalsAscii(sizeValue, "small") || iequalsAscii(sizeValue, "smaller")) {
        em = 0.83f;
      } else if (iequalsAscii(sizeValue, "medium")) {
        em = 1.0f;
      } else if (iequalsAscii(sizeValue, "large")) {
        em = 1.2f;
      } else if (iequalsAscii(sizeValue, "larger")) {
        em = 1.2f;
      } else if (iequalsAscii(sizeValue, "x-large")) {
        em = 1.5f;
      } else if (iequalsAscii(sizeValue, "xx-large")) {
        em = 2.0f;
      }
      if (em > 0.0f) {
        style.fontSize = CssLength{em, CssUnit::Em};
        style.defined.fontSize = 1;
      }
      // Anything else (inherit/initial/unset) leaves the property undefined so the
      // cascade keeps whatever an ancestor set.
    }
  } else if (iequalsAscii(name, "line-height")) {
    // Stored raw like font-size, and for the same reason: the em base is the BLOCK's own font
    // size, which is not known until font-size has been resolved to a font id at layout time.
    // `normal` (and inherit/initial/unset) parses as no length and leaves the property UNSET,
    // so the reader's own leading stands -- the correct answer, not a value to record.
    const std::string_view lhValue = stripTrailingImportant(value);
    CssLength len;
    if (tryInterpretLength(lhValue, len)) {
      // The unitless form is the one CSS itself prefers and the one books use most, but
      // tryInterpretLength has no unit to key on and defaults to Pixels -- which would read
      // `line-height: 1.4` as 1.4 PIXELS and collapse the block to a single band of ink.
      if (isUnitlessNumber(lhValue)) len.unit = CssUnit::Number;
      style.lineHeight = len;
      style.defined.lineHeight = 1;
    }
  } else if (iequalsAscii(name, "letter-spacing")) {
    // Tracking. Stored raw for the same reason line-height is: `0.05em` has to resolve against
    // the BLOCK's own font size. `normal` (and inherit/initial) parses as no length and leaves
    // the property UNSET, which renders identically to 0 but still stops the cascade.
    // A bare number is invalid CSS here (unlike line-height), so the Pixels fallback in
    // tryInterpretLength is the right reading of a unitless value and Number is never produced.
    const std::string_view spacingValue = stripTrailingImportant(value);
    CssLength len;
    if (iequalsAscii(spacingValue, "normal")) {
      // Explicit zero is defined so it cancels inherited tracking.
      style.letterSpacing = CssLength{};
      style.defined.letterSpacing = 1;
    } else if (tryInterpretLength(spacingValue, len)) {
      style.letterSpacing = len;
      style.defined.letterSpacing = 1;
    }
  } else if (iequalsAscii(name, "text-transform")) {
    const std::string_view ttValue = stripTrailingImportant(value);
    bool recognised = true;
    if (iequalsAscii(ttValue, "uppercase")) {
      style.setTextTransform(CssTextTransform::Uppercase);
    } else if (iequalsAscii(ttValue, "lowercase")) {
      style.setTextTransform(CssTextTransform::Lowercase);
    } else if (iequalsAscii(ttValue, "capitalize")) {
      style.setTextTransform(CssTextTransform::Capitalize);
    } else if (iequalsAscii(ttValue, "none")) {
      // Recorded, not ignored: an explicit `none` is how a book cancels an ancestor's uppercase.
      style.setTextTransform(CssTextTransform::None);
    } else {
      // full-width / full-size-kana (the CJK values) and inherit/initial/unset: leave the
      // property alone rather than silently rewriting the text in a way the book did not ask for.
      recognised = false;
    }
    if (recognised) style.defined.textTransform = 1;
  } else if (iequalsAscii(name, "hyphens") || iequalsAscii(name, "-moz-hyphens") ||
             iequalsAscii(name, "-webkit-hyphens") || iequalsAscii(name, "-ms-hyphens") ||
             iequalsAscii(name, "-epub-hyphens") || iequalsAscii(name, "adobe-hyphenate")) {
    // The book may only SUPPRESS hyphenation, never force it on: the user's global Hyphenation
    // setting stays the outer gate (see ParsedText::hyphenationActive). `auto`/`manual` are
    // therefore recorded as "not suppressed" -- which is what makes a child's `hyphens: auto`
    // cancel an ancestor's `hyphens: none` rather than inherit it.
    // Adobe's `adobe-hyphenate: none` is the EPUB2-era spelling of the same request.
    const std::string_view hValue = stripTrailingImportant(value);
    if (iequalsAscii(hValue, "none")) {
      style.setHyphensNone(true);
      style.defined.hyphens = 1;
    } else if (iequalsAscii(hValue, "auto") || iequalsAscii(hValue, "manual")) {
      style.setHyphensNone(false);
      style.defined.hyphens = 1;
    }
  } else if (iequalsAscii(name, "initial-letter") || iequalsAscii(name, "-webkit-initial-letter")) {
    // `initial-letter: N [M]` asks for a drop cap N lines tall. The drop-cap path sizes the letter
    // from its font-size multiple, so N lines is an N em initial -- unless the rule sets its own
    // font-size, which wins whichever order the two are declared in.
    const std::string_view ilValue = trimAsciiWhitespace(stripTrailingImportant(value));
    char buf[8] = {};
    const size_t n = std::min(ilValue.size(), sizeof(buf) - 1);
    memcpy(buf, ilValue.data(), n);
    const int lines = atoi(buf);
    if (lines >= 2 && lines <= 6 && !style.defined.fontSize) {
      style.fontSize = CssLength{static_cast<float>(lines), CssUnit::Em};
      style.defined.fontSize = 1;
    }
  } else if (iequalsAscii(name, "white-space")) {
    // Only what happens to spaces and line breaks matters; nowrap reads as normal.
    const std::string_view wsValue = stripTrailingImportant(value);
    if (iequalsAscii(wsValue, "pre") || iequalsAscii(wsValue, "pre-wrap") || iequalsAscii(wsValue, "break-spaces")) {
      style.setWhiteSpace(CssWhiteSpace::Pre);
      style.defined.whiteSpace = 1;
    } else if (iequalsAscii(wsValue, "pre-line")) {
      style.setWhiteSpace(CssWhiteSpace::PreLine);
      style.defined.whiteSpace = 1;
    } else if (iequalsAscii(wsValue, "normal") || iequalsAscii(wsValue, "nowrap")) {
      style.setWhiteSpace(CssWhiteSpace::Normal);
      style.defined.whiteSpace = 1;
    }
  } else if (iequalsAscii(name, "hyphenate-limit-chars") || iequalsAscii(name, "hyphenate-limit-lines") ||
             iequalsAscii(name, "hyphenate-limit-zone") || iequalsAscii(name, "hyphenate-limit-last") ||
             iequalsAscii(name, "hyphenate-limit-before") || iequalsAscii(name, "hyphenate-limit-after") ||
             iequalsAscii(name, "-moz-hyphenate-limit-chars") || iequalsAscii(name, "-moz-hyphenate-limit-lines") ||
             iequalsAscii(name, "-moz-hyphenate-limit-zone") || iequalsAscii(name, "-moz-hyphenate-limit-last") ||
             iequalsAscii(name, "-moz-hyphenate-limit-before") || iequalsAscii(name, "-moz-hyphenate-limit-after") ||
             iequalsAscii(name, "-webkit-hyphenate-limit-before") ||
             iequalsAscii(name, "-webkit-hyphenate-limit-after") ||
             iequalsAscii(name, "-webkit-hyphenate-limit-chars") ||
             iequalsAscii(name, "-webkit-hyphenate-limit-lines") ||
             iequalsAscii(name, "-webkit-hyphenate-limit-zone") || iequalsAscii(name, "-webkit-hyphenate-limit-last") ||
             iequalsAscii(name, "-ms-hyphenate-limit-chars") || iequalsAscii(name, "-ms-hyphenate-limit-lines") ||
             iequalsAscii(name, "-ms-hyphenate-limit-zone") || iequalsAscii(name, "-ms-hyphenate-limit-last") ||
             iequalsAscii(name, "-ms-hyphenate-limit-before") || iequalsAscii(name, "-ms-hyphenate-limit-after") ||
             iequalsAscii(name, "-epub-hyphenate-limit-chars") || iequalsAscii(name, "-epub-hyphenate-limit-lines") ||
             iequalsAscii(name, "-epub-hyphenate-limit-zone") || iequalsAscii(name, "-epub-hyphenate-limit-last") ||
             iequalsAscii(name, "-epub-hyphenate-limit-before") || iequalsAscii(name, "-epub-hyphenate-limit-after")) {
    // Accepted and ignored, deliberately. The hyphenator's break points come from the pattern
    // dictionary, not from a per-book budget, so there is nothing here to honour -- but naming
    // the family keeps 18 declarations out of the "unknown property" bucket, where they would
    // otherwise be counted as a gap that still needs closing.
  } else if (iequalsAscii(name, "page-break-before") || iequalsAscii(name, "break-before") ||
             iequalsAscii(name, "page-break-after") || iequalsAscii(name, "break-after") ||
             iequalsAscii(name, "page-break-inside") || iequalsAscii(name, "break-inside")) {
    // Both spellings, one code path: EPUB3 books ship the CSS3 break-* names, EPUB2 books the
    // page-break-* ones, and plenty of trade stylesheets carry both for the same element.
    const CssPageBreak resolved = interpretPageBreak(stripTrailingImportant(value));
    if (resolved != CssPageBreak::Auto) {
      const CssPageBreakSlot slot =
          (iequalsAscii(name, "page-break-inside") || iequalsAscii(name, "break-inside")) ? CssPageBreakSlot::Inside
          : (iequalsAscii(name, "page-break-after") || iequalsAscii(name, "break-after")) ? CssPageBreakSlot::After
                                                                                          : CssPageBreakSlot::Before;
      style.setPageBreak(slot, resolved);
      style.defined.pageBreak = 1;
    }
  } else if (iequalsAscii(name, "font-family")) {
    style.fontFamilyKey = fontFamilyListKey(value);
    style.defined.fontFamily = 1;
  } else if (iequalsAscii(name, "font-variant") || iequalsAscii(name, "font-variant-caps")) {
    // Only small-caps matters for rendering; anything else resets to normal.
    style.fontVariant =
        (value.find("small-caps") != std::string_view::npos) ? CssFontVariant::SmallCaps : CssFontVariant::Normal;
    style.defined.fontVariant = 1;
  } else if (iequalsAscii(name, "list-style-type") || iequalsAscii(name, "list-style")) {
    style.listStyleType = interpretListStyleType(value);
    style.defined.listStyleType = 1;
  } else if (iequalsAscii(name, "color")) {
    // Only the luma is kept, and only until the rule block closes -- see InkColors and
    // resolveInkMode(). An unparseable colour records nothing, so the cascade keeps whatever an
    // ancestor set instead of this rule asserting a polarity it could not derive.
    uint8_t luma = 0;
    if (tryParseColorLuma(value, luma)) ink.textLuma = luma;
  } else if (iequalsAscii(name, "background-color")) {
    uint8_t luma = 0;
    if (tryParseColorLuma(value, luma)) ink.bgLuma = luma;
  } else if (iequalsAscii(name, "background")) {
    uint8_t luma = 0;
    if (tryParseBackgroundShorthandLuma(value, luma)) ink.bgLuma = luma;
  } else if (iequalsAscii(name, "margin-top")) {
    style.marginTop = interpretMargin(value);
    style.defined.marginTop = 1;
  } else if (iequalsAscii(name, "margin-bottom")) {
    style.marginBottom = interpretMargin(value);
    style.defined.marginBottom = 1;
  } else if (iequalsAscii(name, "margin-left")) {
    style.marginLeft = interpretMargin(value);
    style.defined.marginLeft = 1;
  } else if (iequalsAscii(name, "margin-right")) {
    style.marginRight = interpretMargin(value);
    style.defined.marginRight = 1;
  } else if (iequalsAscii(name, "margin")) {
    std::string_view margins[4];
    const size_t count = collectEdgeValueTokens(value, margins);
    if (count > 0) {
      style.marginTop = interpretMargin(margins[0]);
      style.marginRight = count >= 2 ? interpretMargin(margins[1]) : style.marginTop;
      style.marginBottom = count >= 3 ? interpretMargin(margins[2]) : style.marginTop;
      style.marginLeft = count >= 4 ? interpretMargin(margins[3]) : style.marginRight;
      style.defined.marginTop = style.defined.marginRight = style.defined.marginBottom = style.defined.marginLeft = 1;
    }
  } else if (iequalsAscii(name, "border-style")) {
    // Per-edge mask following the CSS 1/2/3/4-value edge rule (top, right, bottom, left).
    // A full mask is a boxed/kakomi block; a partial mask (e.g. "solid none none none",
    // EBPAJ .k-solid-top) is a separator rule on that edge.
    std::string_view sides[4];
    const size_t count = collectEdgeValueTokens(value, sides);
    uint8_t edges = 0;
    if (count > 0) {
      auto styled = [&](const std::string_view v) { return !iequalsAscii(v, "none") && !iequalsAscii(v, "hidden"); };
      const std::string_view top = sides[0];
      const std::string_view right = count >= 2 ? sides[1] : sides[0];
      const std::string_view bottom = count >= 3 ? sides[2] : sides[0];
      const std::string_view left = count >= 4 ? sides[3] : right;
      if (styled(top)) edges |= CssStyle::BORDER_TOP;
      if (styled(right)) edges |= CssStyle::BORDER_RIGHT;
      if (styled(bottom)) edges |= CssStyle::BORDER_BOTTOM;
      if (styled(left)) edges |= CssStyle::BORDER_LEFT;
      // Each side takes its own token's style and keeps a width an earlier declaration gave it.
      const std::string_view tokens[4] = {top, right, bottom, left};
      for (size_t side = 0; side < 4; ++side) {
        const uint8_t width = style.borderSides[side] ? CssStyle::lineWidthOf(style.borderSides[side]) : 1;
        style.setBorderSide(side, styled(tokens[side]), borderLineStyleFrom(tokens[side]), width);
      }
    }
    style.setBorderSpec(edges, borderLineStyleFrom(value), 1);
    style.defined.border = 1;
  } else if (iequalsAscii(name, "border")) {
    // Shorthand ("1px solid #000" / "none"): a stroke-style keyword means all four sides.
    const bool styled =
        value.find("solid") != std::string_view::npos || value.find("double") != std::string_view::npos ||
        value.find("dashed") != std::string_view::npos || value.find("dotted") != std::string_view::npos;
    style.setBorderSpec(styled ? CssStyle::BORDER_ALL : 0, borderLineStyleFrom(value), borderLineWidthFrom(value));
    style.setBorderSides(styled ? CssStyle::BORDER_ALL : 0, borderLineStyleFrom(value), borderLineWidthFrom(value));
    style.defined.border = 1;
  } else if (iequalsAscii(name, "border-top") || iequalsAscii(name, "border-bottom") ||
             iequalsAscii(name, "border-left") || iequalsAscii(name, "border-right")) {
    // Per-side shorthands ("border-bottom: 1px solid #333"): books use these as
    // separator rules under headings and table rows. Merge into the edge mask
    // (|=/&~) so several per-side declarations in one rule compose instead of
    // overwriting each other.
    const bool styled =
        value.find("solid") != std::string_view::npos || value.find("double") != std::string_view::npos ||
        value.find("dashed") != std::string_view::npos || value.find("dotted") != std::string_view::npos;
    uint8_t bit = CssStyle::BORDER_TOP;
    size_t side = 0;
    if (iequalsAscii(name, "border-bottom")) {
      bit = CssStyle::BORDER_BOTTOM;
      side = 2;
    } else if (iequalsAscii(name, "border-left")) {
      bit = CssStyle::BORDER_LEFT;
      side = 3;
    } else if (iequalsAscii(name, "border-right")) {
      bit = CssStyle::BORDER_RIGHT;
      side = 1;
    }
    style.setBorderSide(side, styled, borderLineStyleFrom(value), borderLineWidthFrom(value));
    uint8_t edges = style.borderEdgeMask();
    edges = styled ? static_cast<uint8_t>(edges | bit) : static_cast<uint8_t>(edges & ~bit);
    if (styled) {
      style.setBorderSpec(edges, borderLineStyleFrom(value), borderLineWidthFrom(value));
    } else {
      style.setBorderEdgeMask(edges);
    }
    style.defined.border = 1;
  } else if (iequalsAscii(name, "font")) {
    // font shorthand ("italic small-caps bold 1em/1.4 serif"): only the style, variant and
    // weight keywords render here -- size and family are the reader's settings. Matching whole
    // tokens rather than substrings also stops a family name like "BoldFace" from registering
    // as bold.
    forEachDelimitedToken(value, isAsciiWhitespace, [&style](const std::string_view token) {
      if (iequalsAscii(token, "italic") || iequalsAscii(token, "oblique")) {
        style.fontStyle = CssFontStyle::Italic;
        style.defined.fontStyle = 1;
      } else if (iequalsAscii(token, "bold")) {
        style.fontWeight = CssFontWeight::Bold;
        style.defined.fontWeight = 1;
      } else if (iequalsAscii(token, "small-caps")) {
        style.fontVariant = CssFontVariant::SmallCaps;
        style.defined.fontVariant = 1;
      }
    });
  } else if (iequalsAscii(name, "padding-top")) {
    style.paddingTop = interpretLength(value);
    style.defined.paddingTop = 1;
  } else if (iequalsAscii(name, "padding-bottom")) {
    style.paddingBottom = interpretLength(value);
    style.defined.paddingBottom = 1;
  } else if (iequalsAscii(name, "padding-left")) {
    style.paddingLeft = interpretLength(value);
    style.defined.paddingLeft = 1;
  } else if (iequalsAscii(name, "padding-right")) {
    style.paddingRight = interpretLength(value);
    style.defined.paddingRight = 1;
  } else if (iequalsAscii(name, "padding")) {
    std::string_view paddings[4];
    const size_t count = collectEdgeValueTokens(value, paddings);
    if (count > 0) {
      style.paddingTop = interpretLength(paddings[0]);
      style.paddingRight = count >= 2 ? interpretLength(paddings[1]) : style.paddingTop;
      style.paddingBottom = count >= 3 ? interpretLength(paddings[2]) : style.paddingTop;
      style.paddingLeft = count >= 4 ? interpretLength(paddings[3]) : style.paddingRight;
      style.defined.paddingTop = style.defined.paddingRight = style.defined.paddingBottom = style.defined.paddingLeft =
          1;
    }
  } else if (iequalsAscii(name, "height")) {
    CssLength len;
    if (tryInterpretLength(value, len)) {
      style.imageHeight = len;
      style.defined.imageHeight = 1;
    }
  } else if (iequalsAscii(name, "width") || iequalsAscii(name, "max-width")) {
    CssLength len;
    if (tryInterpretLength(value, len)) {
      style.imageWidth = len;
      style.defined.imageWidth = 1;
    }
  } else if (iequalsAscii(name, "display")) {
    if (iequalsAscii(value, "none")) {
      style.display = CssDisplay::None;
    } else if (iequalsAscii(value, "inline-block")) {
      style.display = CssDisplay::InlineBlock;
    } else {
      style.display = CssDisplay::Block;
    }
    style.defined.display = 1;
  } else if (iequalsAscii(name, "direction")) {
    if (iequalsAscii(value, "rtl")) {
      style.direction = CssTextDirection::Rtl;
      style.defined.direction = 1;
    } else if (iequalsAscii(value, "ltr")) {
      style.direction = CssTextDirection::Ltr;
      style.defined.direction = 1;
    }
  } else if (iequalsAscii(name, "vertical-align")) {
    if (iequalsAscii(value, "super")) {
      style.verticalAlign = CssVerticalAlign::Super;
      style.defined.verticalAlign = 1;
    } else if (iequalsAscii(value, "sub")) {
      style.verticalAlign = CssVerticalAlign::Sub;
      style.defined.verticalAlign = 1;
    } else {
      // Numeric offsets: publishers commonly write footnote references as
      // ".apnb { vertical-align: 70%; font-size: 60% }" instead of the super/sub keywords.
      // Any positive raise reads as superscript, any negative as subscript; keyword values
      // like baseline/middle fail tryInterpretLength and stay ignored.
      CssLength len;
      if (tryInterpretLength(stripTrailingImportant(value), len) && len.value != 0.0f) {
        style.verticalAlign = len.value > 0 ? CssVerticalAlign::Super : CssVerticalAlign::Sub;
        style.defined.verticalAlign = 1;
      }
    }
  }
}

// Minimum luma separation before a rule counts as light-on-dark. 64 is a quarter of the 0..255
// range: high enough that a subtle tint stays Normal (white on #ddd is a delta of 34), low enough
// that the panels books actually draw do invert (the h1 trap's #fff on #a7a9ac is 87).
//
// The asymmetry is deliberate. Normal draws black text on the untouched page, which is legible
// whatever the book intended, so a missed inversion costs only fidelity. Only Inverted can be
// wrong in a way that hurts -- it commits a whole block to a black panel.
constexpr int16_t INK_INVERT_MIN_LUMA_DELTA = 64;
// A background between these lumas, under dark text, is drawn as a light gray panel. Near-white
// backgrounds are the page itself; darker ones would bury black text on a 1-bit dither.
constexpr int16_t INK_SHADE_MIN_BG_LUMA = 150;
constexpr int16_t INK_SHADE_MAX_BG_LUMA = 240;

void CssParser::resolveInkMode(CssStyle& style, const InkColors& ink) {
  // Said nothing about colour: leave the property unset so an ancestor's polarity still applies.
  if (!ink.any()) return;

  // The unspecified side falls back to the page's own polarity: black text on a white page. That
  // is what makes a lone `color:#fff` come out Normal (delta 0, drawn black and therefore
  // visible) and a lone dark `background-color` come out Normal too -- inverting there would put
  // the book's default BLACK text on a black panel.
  const int16_t textLuma = ink.textLuma != InkColors::UNSET ? ink.textLuma : 0;
  const int16_t bgLuma = ink.bgLuma != InkColors::UNSET ? ink.bgLuma : 255;
  if (textLuma - bgLuma >= INK_INVERT_MIN_LUMA_DELTA) {
    style.inkMode = CssInkMode::Inverted;
  } else if (ink.bgLuma != InkColors::UNSET && bgLuma >= INK_SHADE_MIN_BG_LUMA && bgLuma <= INK_SHADE_MAX_BG_LUMA &&
             bgLuma - textLuma >= INK_INVERT_MIN_LUMA_DELTA) {
    style.inkMode = CssInkMode::Shaded;
  } else {
    style.inkMode = CssInkMode::Normal;
  }
  style.defined.inkMode = 1;
}

CssStyle CssParser::parseDeclarations(std::string_view declBlock) {
  CssStyle style;
  InkColors ink;

  size_t start = 0;
  for (size_t i = 0; i <= declBlock.size(); ++i) {
    if (i == declBlock.size() || declBlock[i] == ';') {
      if (i > start) {
        parseDeclarationIntoStyle(declBlock.substr(start, i - start), style, ink);
      }
      start = i + 1;
    }
  }
  resolveInkMode(style, ink);

  return style;
}

// Rule processing

void CssParser::processRuleBlockWithStyle(std::string_view selectorGroup, const CssStyle& style) {
  // Skip rules that don't define any supported properties to save RAM.
  if (!style.defined.anySet()) {
    return;
  }

  // With an active incremental cache append, keep the resident map SMALL by flushing it to the
  // cache file periodically -- even mid-stylesheet. One real book's 818-rule stylesheet needs
  // ~100KB as a map, more than the warm-path heap has, so without this the parse truncates at
  // ~90% every time and the (partial) cache is discarded on every open. The map is only a write
  // buffer here: duplicate selectors across flush boundaries become separate records that
  // loadFromCache merges back in order (applyOver), same as a live parse would.
  constexpr size_t CACHE_FLUSH_RULE_THRESHOLD = 200;  // ~25KB resident worst case
  if (cacheAppendActive_ && ruleCount() >= CACHE_FLUSH_RULE_THRESHOLD) {
    appendRulesToCache();
    clear();
  }

  // Check if we've reached the rule limit before processing
  if (ruleCount() >= MAX_RULES) {
    LOG_DBG("CSS", "Reached max rules limit (%zu), stopping CSS parsing", MAX_RULES);
    return;
  }

  // Walk comma-separated selectors in place — no vector allocation. Selectors
  // with unsupported syntax (combinators, attributes, pseudo, etc.) are skipped
  // silently; the only heap allocation per kept selector is the std::string
  // map key, which is unavoidable since the map owns its keys.
  bool limitReached = false;
  forEachDelimitedToken(
      selectorGroup, [](char c) { return c == ','; },
      [&](std::string_view sel) {
        if (limitReached) return;

        if (sel.size() > MAX_SELECTOR_LENGTH) {
          LOG_DBG("CSS", "Selector too long (%zu > %zu), skipping", sel.size(), MAX_SELECTOR_LENGTH);
          return;
        }

        // Normalize the selector into the key it is stored under, or drop it.
        // CssSelector::parse accepts `tag`, `.class`, `tag.class`, and two of those joined by
        // a descendant or child combinator; everything else (pseudo, attribute, id, sibling,
        // and three-compound selectors) is rejected -- see CssSelector.h.
        CssSelector::Selector parsed;
        if (!CssSelector::parse(sel, parsed)) {
          return;  // unsupported selector syntax
        }

        // The EBPAJ template's writing-mode scoping keeps its own key space and takes
        // precedence over ordinary descendant storage: `.hltr X` / `.vrtl X` (the body carries
        // class hltr or vrtl) carry the entire h/v split of the standard Japanese template
        // (margins, indents, rules), and are stored under a scope-prefixed key ("h|X" / "v|X";
        // '|' can never appear in a real selector) that only scope-aware lookups
        // (resolveStyle's "h|", the vertical collector's "v|") ever find. Storing `.vrtl X` as
        // an ordinary descendant rule instead would let the HORIZONTAL engine apply
        // vertical-only styling to a Japanese book -- the one mis-match this whole area has to
        // avoid. `.hltr > X` stays dropped exactly as it was before compound support: routing
        // it through the scope would widen it to every X, and routing it through the generic
        // path would need the `.vrtl` twin to behave differently from its sibling spelling.
        const bool scopedSelector =
            parsed.combinator == CssSelector::DESCENDANT_COMBINATOR && parsed.ancestor.tag.empty() &&
            (iequalsAscii(parsed.ancestor.cls, "hltr") || iequalsAscii(parsed.ancestor.cls, "vrtl"));
        std::string builtKey;
        if (scopedSelector) {
          builtKey += iequalsAscii(parsed.ancestor.cls, "hltr") ? "h|" : "v|";
          // The pseudo-element travels with the subject. Dropping it here would store
          // `.hltr p::first-letter` under the plain key "h|p", where resolveStyle's own "h|"
          // twin lookup finds it -- applying a drop cap's font-size to the whole paragraph.
          const CssSelector::Selector subjectOnly{{}, parsed.subject, 0, parsed.firstLetter};
          CssSelector::forEachKeyPiece(
              subjectOnly, [&builtKey](const std::string_view piece) { builtKey.append(piece.data(), piece.size()); });
          sel = builtKey;
        } else if (parsed.combinator != 0 || parsed.firstLetter) {
          // Normalized compound key: `.callout   p` and `blockquote > p` both collapse to the
          // single-character-combinator form, so the two spellings share one rule.
          // A simple selector would otherwise be stored under its RAW text, which is only the
          // normalized key when the author happened to write the two-colon pseudo -- the CSS 2.1
          // `p:first-letter` would land under a key no lookup ever spells, and would not even
          // set hasFirstLetterRules_.
          builtKey.reserve(sel.size());
          CssSelector::forEachKeyPiece(
              parsed, [&builtKey](const std::string_view piece) { builtKey.append(piece.data(), piece.size()); });
          sel = builtKey;
        }

        // Once a pool has refused to grow, stop adding rules; the stored ones still resolve.
        if (ruleGrowthStopped_) {
          limitReached = true;
          return;
        }

        // Store or merge. Selectors are compared case-insensitively, so two that differ only
        // in ASCII case land on the same entry and merge.
        switch (insertOrMerge(sel, style)) {
          case RuleInsertResult::Inserted:
          case RuleInsertResult::Merged:
            break;
          case RuleInsertResult::Limit:
            // A design ceiling, not a transient failure: unlike an OOM this does NOT set
            // heapTruncated_, so a stylesheet that simply has more rules than fit is still
            // cached rather than re-parsed on every open.
            LOG_DBG("CSS", "Reached CSS rule store limit at %u rules", entryCount_);
            ruleGrowthStopped_ = true;
            limitReached = true;
            return;
          case RuleInsertResult::OutOfMemory:
            // Every pool allocation is nothrow, so a failure to grow returns here instead of
            // aborting the way the old map's internal operator new did under -fno-exceptions
            // (a real device crash report showed abort() inside that emplace). The rules
            // parsed so far are kept; the rest of this file is skipped.
            LOG_ERR("CSS", "OOM growing CSS rule store at %u rules; skipping remaining selectors", entryCount_);
            ruleGrowthStopped_ = true;
            limitReached = true;
            heapTruncated_ = true;  // transient drop -- blocks saveToCache (unlike the cap)
            return;
        }
        noteCombinatorsIn(sel);
      });
}

void CssParser::noteCombinatorsIn(const std::string_view key) {
  if (key.find(CssSelector::DESCENDANT_COMBINATOR) != std::string_view::npos) hasDescendantRules_ = true;
  if (key.find(CssSelector::CHILD_COMBINATOR) != std::string_view::npos) hasChildRules_ = true;
  bool firstLetter = false;
  CssSelector::withoutFirstLetterPseudo(key, firstLetter);
  if (firstLetter) hasFirstLetterRules_ = true;
}

// Main parsing entry point

bool CssParser::loadFromStream(HalFile& source) {
  if (!source) {
    LOG_ERR("CSS", "Cannot read from invalid file");
    return false;
  }

  size_t totalRead = 0;

  // Use stack-allocated buffers for parsing to avoid heap reallocations
  StackBuffer selector;
  StackBuffer declBuffer;

  bool inComment = false;
  bool maybeSlash = false;
  bool prevStar = false;

  bool inAtRule = false;
  int atDepth = 0;
  // Top-level at-rule text up to its ';' or '{': only @import is read from it. A longer prelude is
  // cut short, so its path matches no stylesheet and the import is skipped (logged).
  char atPrelude[96];
  size_t atPreludeLen = 0;
#if CROSSPOINT_VECTOR_FONTS
  // An @font-face body, read whole so its declarations can be parsed together. A longer body
  // (many src fallbacks) is cut short; the parse then reads only what fit.
  char fontFaceBody[512];
  size_t fontFaceLen = 0;
#endif
  bool inFontFace = false;

  int bodyDepth = 0;
  bool skippingRule = false;
  CssStyle currentStyle;
  // Scoped to the rule block being read, exactly like currentStyle: colours are only comparable
  // against each other within one block, and nothing about them outlives resolveInkMode().
  InkColors currentInk;

  auto handleChar = [&](const char c) {
    if (inAtRule) {
      if (c == '{') {
#if CROSSPOINT_VECTOR_FONTS
        if (atDepth == 0) {
          inFontFace = startsWithFontFace(std::string_view(atPrelude, atPreludeLen));
          fontFaceLen = 0;
        }
#endif
        ++atDepth;
      } else if (c == '}') {
        if (atDepth > 0) --atDepth;
        if (atDepth == 0) {
          inAtRule = false;
#if CROSSPOINT_VECTOR_FONTS
          if (inFontFace) recordFontFace(std::string_view(fontFaceBody, fontFaceLen));
#endif
          inFontFace = false;
        }
      } else if (inFontFace && atDepth == 1) {
#if CROSSPOINT_VECTOR_FONTS
        if (fontFaceLen < sizeof(fontFaceBody)) fontFaceBody[fontFaceLen++] = c;
#endif
      } else if (c == ';' && atDepth == 0) {
        inAtRule = false;
        const std::string_view target = importTarget(std::string_view(atPrelude, atPreludeLen));
        if (!target.empty()) recordImport(target);
      } else if (atDepth == 0 && atPreludeLen < sizeof(atPrelude)) {
        atPrelude[atPreludeLen++] = c;
      }
      return;
    }

    if (bodyDepth == 0) {
      if (selector.empty() && isAsciiWhitespace(c)) {
        return;
      }
      if (c == '@' && selector.empty()) {
        inAtRule = true;
        atDepth = 0;
        atPreludeLen = 0;
        return;
      }
      if (c == '{') {
        bodyDepth = 1;
        currentStyle = CssStyle{};
        currentInk = InkColors{};
        declBuffer.clear();
        if (selector.size() > MAX_SELECTOR_LENGTH * 4) {
          skippingRule = true;
        }
        return;
      }
      selector.push_back(c);
      return;
    }

    // bodyDepth > 0
    if (c == '{') {
      ++bodyDepth;
      return;
    }
    if (c == '}') {
      --bodyDepth;
      if (bodyDepth == 0) {
        if (!skippingRule && !declBuffer.empty()) {
          parseDeclarationIntoStyle(declBuffer, currentStyle, currentInk);
        }
        if (!skippingRule) {
          resolveInkMode(currentStyle, currentInk);
          processRuleBlockWithStyle(selector, currentStyle);
        }
        selector.clear();
        declBuffer.clear();
        skippingRule = false;
        return;
      }
      return;
    }
    if (bodyDepth > 1) {
      return;
    }
    if (!skippingRule) {
      if (c == ';') {
        if (!declBuffer.empty()) {
          parseDeclarationIntoStyle(declBuffer, currentStyle, currentInk);
          declBuffer.clear();
        }
      } else {
        declBuffer.push_back(c);
      }
    }
  };

  char buffer[READ_BUFFER_SIZE];
  while (source.available()) {
    int bytesRead = source.read(buffer, sizeof(buffer));
    if (bytesRead <= 0) break;

    totalRead += static_cast<size_t>(bytesRead);

    for (int i = 0; i < bytesRead; ++i) {
      const char c = buffer[i];

      if (inComment) {
        if (prevStar && c == '/') {
          inComment = false;
          prevStar = false;
          continue;
        }
        prevStar = c == '*';
        continue;
      }

      if (maybeSlash) {
        if (c == '*') {
          inComment = true;
          maybeSlash = false;
          prevStar = false;
          continue;
        }
        handleChar('/');
        maybeSlash = false;
        // fall through to process current char
      }

      if (c == '/') {
        maybeSlash = true;
        continue;
      }

      handleChar(c);
    }
  }

  if (maybeSlash) {
    handleChar('/');
  }

  LOG_DBG("CSS", "Parsed %zu rules from %zu bytes", ruleCount(), totalRead);
  return true;
}

// Style resolution

CssStyle CssParser::resolveStyle(const std::string_view tagName, const std::string_view classAttr,
                                 const CssElementPath* path) const {
  // Matching rules are collected first and applied in ascending specificity afterwards,
  // because the enumeration order is not the cascade order once compound selectors exist:
  // `div p` (1+1) must apply before `.note` (16), which is found later, and `.callout p`
  // (16+1) ties with `p.note` (1+16). Storage is a fixed stack array: an element matching more
  // than MAX_CANDIDATES rules has never been observed, and the overflow path drops the
  // LOWEST-specificity match, which is the one the rest would have overridden anyway.
  //
  // A specificity tie is broken by source order, as in CSS. A selector's position in the
  // append-only selector pool is the order it first appeared (the cache is written in that
  // order, so it survives a reload); a repeated selector is merged into its first occurrence,
  // so it ranks there. An "h|" twin ranks after every unscoped rule of its specificity, since it
  // restates its unscoped form for the horizontal engine.
  struct Candidate {
    const CssStyle* style;
    uint8_t spec;
    uint32_t order;
  };
  constexpr size_t MAX_CANDIDATES = 16;
  Candidate candidates[MAX_CANDIDATES];
  size_t candidateCount = 0;

  const auto addCandidate = [&](const CssStyle* style, const uint8_t spec, const uint32_t order) {
    if (candidateCount < MAX_CANDIDATES) {
      candidates[candidateCount++] = Candidate{style, spec, order};
      return;
    }
    size_t weakest = 0;
    for (size_t i = 1; i < candidateCount; ++i) {
      if (candidates[i].spec < candidates[weakest].spec) weakest = i;
    }
    if (candidates[weakest].spec >= spec) return;  // nothing to gain by swapping
    for (size_t i = weakest; i + 1 < candidateCount; ++i) candidates[i] = candidates[i + 1];
    candidates[candidateCount - 1] = Candidate{style, spec, order};
  };

  // A simple selector also has a "h|"-scoped twin (the EBPAJ template's `.hltr X`
  // horizontal-mode variant), which applies over its unscoped form at the same specificity:
  // this resolver feeds the HORIZONTAL layout engine, which renders exactly what those rules
  // describe. The vertical engine reads the "v|" scope through collectVerticalStyles().
  constexpr uint32_t SCOPED_ORDER = 1u << 31;
  const auto emit = [&](const std::string_view* pieces, const size_t count, const uint8_t spec, const bool simple) {
    bool exact = false;
    size_t index = lowerBound(pieces, count, exact);
    if (exact) addCandidate(&styleRef(entries_[index].styleIndex), spec, entries_[index].offset);
    if (!simple) return;
    std::string_view scoped[CssSelector::MAX_KEY_PIECES + 1];
    scoped[0] = "h|";
    for (size_t i = 0; i < count; ++i) scoped[i + 1] = pieces[i];
    index = lowerBound(scoped, count + 1, exact);
    if (exact) addCandidate(&styleRef(entries_[index].styleIndex), spec, SCOPED_ORDER | entries_[index].offset);
  };

  // The ancestor walk is skipped entirely unless the table actually holds a compound rule,
  // so a book without them does exactly the lookups it did before compound support existed.
  const bool walkAncestors = path != nullptr && (hasDescendantRules_ || hasChildRules_);
  const size_t ancestorCount = walkAncestors ? path->ancestorCount() : 0;
  CssSelector::forEachCandidate(
      CssSelector::ElementRef{tagName, classAttr}, [path](const size_t i) { return path->ancestor(i); }, ancestorCount,
      walkAncestors && path->parentRecorded(), hasDescendantRules_, hasChildRules_, emit);

  // Insertion sort, ascending (specificity, source order): later rules apply over earlier ones.
  for (size_t i = 1; i < candidateCount; ++i) {
    const Candidate v = candidates[i];
    size_t j = i;
    while (j > 0 && (candidates[j - 1].spec > v.spec ||
                     (candidates[j - 1].spec == v.spec && candidates[j - 1].order > v.order))) {
      candidates[j] = candidates[j - 1];
      --j;
    }
    candidates[j] = v;
  }

  CssStyle result;
  for (size_t i = 0; i < candidateCount; ++i) result.applyOver(*candidates[i].style);
  return result;
}

bool CssParser::resolveFirstLetterFontSize(const std::string_view tagName, const std::string_view classAttr,
                                           const CssElementPath* path, CssLength& out) const {
  if (!hasFirstLetterRules_) return false;

  // Same candidate enumeration and cascade as resolveStyle(), with the pseudo-element suffix
  // appended to every key tried -- which is what makes these rules reachable at all, since
  // forEachCandidate only ever spells ordinary element keys. Tracking the winner by specificity
  // as we go (rather than collecting and sorting) is enough here: one property, so a
  // higher-specificity match simply replaces the previous one and there is nothing to merge.
  // Ties keep the LATER match, matching resolveStyle's stable-sort tie-break.
  const CssStyle* best = nullptr;
  uint8_t bestSpec = 0;

  const auto consider = [&](const std::string_view* keyed, const size_t count, const uint8_t spec) {
    const CssStyle* style = findStyle(keyed, count);
    if (style != nullptr && style->hasFontSize() && (best == nullptr || spec >= bestSpec)) {
      best = style;
      bestSpec = spec;
    }
  };

  const auto emit = [&](const std::string_view* pieces, const size_t count, const uint8_t spec, const bool simple) {
    // Room for the "h|" scope prefix, the key itself and the pseudo-element suffix.
    std::string_view keyed[CssSelector::MAX_KEY_PIECES + 2];
    for (size_t i = 0; i < count; ++i) keyed[i] = pieces[i];
    keyed[count] = CssSelector::FIRST_LETTER_PSEUDO;
    consider(keyed, count + 1, spec);

    // The EBPAJ horizontal-mode twin, exactly as resolveStyle tries it for simple selectors:
    // `.hltr p::first-letter` is stored as "h|p::first-letter" and is unreachable without this.
    if (!simple) return;
    keyed[0] = "h|";
    for (size_t i = 0; i < count; ++i) keyed[i + 1] = pieces[i];
    keyed[count + 1] = CssSelector::FIRST_LETTER_PSEUDO;
    consider(keyed, count + 2, spec);
  };

  const bool walkAncestors = path != nullptr && (hasDescendantRules_ || hasChildRules_);
  const size_t ancestorCount = walkAncestors ? path->ancestorCount() : 0;
  CssSelector::forEachCandidate(
      CssSelector::ElementRef{tagName, classAttr}, [path](const size_t i) { return path->ancestor(i); }, ancestorCount,
      walkAncestors && path->parentRecorded(), hasDescendantRules_, hasChildRules_, emit);

  if (best == nullptr) return false;
  out = best->fontSize;
  return true;
}

// Inline style parsing (static - doesn't need rule database)

CssStyle CssParser::parseInlineStyle(std::string_view styleValue) { return parseDeclarations(styleValue); }

// Cache serialization

// Cache file name (version is CssParser::CSS_CACHE_VERSION)
constexpr char rulesCache[] = "/css_rules.cache";
// The incremental append writes here and only replaces rulesCache once the whole parse
// has succeeded. A re-parse that runs out of heap partway therefore leaves the previous
// cache intact instead of destroying a good one -- truncating rulesCache up front meant a
// transient failure (an SD open that lost a race, a parse abandoned on low heap) left the
// book permanently unstyled until some later open happened to complete a full parse.
constexpr char rulesCacheTmp[] = "/css_rules.cache.tmp";
// @font-face rules, beside the rule cache (CssParser::saveFontFaces).
constexpr char fontFacesCache[] = "/css_fonts.cache";
constexpr char verticalStylesCache[] = "/css_vstyles.cache";

bool CssParser::hasCache() const { return hasCacheAt(cachePath); }

bool CssParser::hasCacheAt(const std::string& bookCachePath) {
  return Storage.exists((bookCachePath + rulesCache).c_str());
}

void CssParser::deleteCache() const {
  invalidateVerticalMemo();
  if (hasCache()) Storage.remove((cachePath + rulesCache).c_str());
  if (Storage.exists((cachePath + fontFacesCache).c_str())) Storage.remove((cachePath + fontFacesCache).c_str());
}

bool CssParser::saveToCache() const {
  if (cachePath.empty()) {
    return false;
  }
  // A heap-truncated parse dropped selectors mid-file. Persisting the partial table would make
  // it THE styling for every future open of this book (confirmed on an X3: 604 of 818 rules
  // cached after a low-heap re-parse). Skip the save; the next open re-parses with -- ideally --
  // a healthier heap.
  if (heapTruncated_) {
    LOG_ERR("CSS", "Parse was heap-truncated (%zu rules); refusing to cache partial rule table", ruleCount());
    return false;
  }

  invalidateVerticalMemo();
  HalFile file;
  if (!Storage.openFileForWrite("CSS", cachePath + rulesCache, file)) {
    return false;
  }

  // Write version
  file.write(CssParser::CSS_CACHE_VERSION);

  // Write rule count
  const auto storedRules = static_cast<uint16_t>(entryCount_);
  file.write(reinterpret_cast<const uint8_t*>(&storedRules), sizeof(storedRules));
  // An empty stylesheet table: the in-memory map has merged its sources, so every record is
  // written without one and applies to every chapter.
  file.write(static_cast<uint8_t>(0));

  // Records go out in source order, so a reload re-inserts them in that order and the selector
  // pool positions the cascade breaks ties with survive the round trip.
  const auto order = sourceOrder();
  for (uint16_t i = 0; i < entryCount_; ++i) {
    const uint16_t entry = order ? order[i] : i;
    writeRuleRecord(file, SOURCE_UNKNOWN, selectorAt(entry), styleAt(entry));
  }

  LOG_DBG("CSS", "Saved %u rules to cache", storedRules);
  return true;
}

// One serialized rule record: selectorLen(2) + selector + 5 enum bytes + 14 CssLength
// (float value + unit byte) + display + verticalAlign + borderEdges + textEmphasis +
// fontVariant + listStyleType + inkMode + pageBreaks + textFlags + 4 border sides + definedBits(4)
// = selectorLen + 92 bytes.
// The framing constants (CSS_LEADING_ENUM_BYTES / CSS_LENGTH_FIELD_COUNT /
// CSS_TRAILING_ENUM_BYTES, file scope) must describe exactly what this function writes --
// every reader below is derived from them.
// Fixed-size style body, in the cache record's byte order. ONE definition, shared by the
// cache writer and internStyle()'s deduplication -- comparing encoded bodies sidesteps the
// struct padding that makes a raw memcmp of two CssStyle unreliable.
void CssParser::encodeStyleWire(const CssStyle& style, uint8_t* out) {
  size_t at = 0;
  const auto putByte = [&](const uint8_t value) { out[at++] = value; };
  const auto putFloat = [&](const float value) {
    memcpy(out + at, &value, sizeof(value));  // unaligned-safe on RISC-V
    at += sizeof(value);
  };

  putByte(static_cast<uint8_t>(style.textAlign));
  putByte(static_cast<uint8_t>(style.fontStyle));
  putByte(static_cast<uint8_t>(style.fontWeight));
  putByte(static_cast<uint8_t>(style.textDecoration));
  putByte(static_cast<uint8_t>(style.direction));

  const auto putLength = [&](const CssLength& len) {
    putFloat(len.value);
    putByte(static_cast<uint8_t>(len.unit));
  };

  putLength(style.textIndent);
  putLength(style.marginTop);
  putLength(style.marginBottom);
  putLength(style.marginLeft);
  putLength(style.marginRight);
  putLength(style.paddingTop);
  putLength(style.paddingBottom);
  putLength(style.paddingLeft);
  putLength(style.paddingRight);
  putLength(style.imageHeight);
  putLength(style.imageWidth);
  putLength(style.fontSize);
  putLength(style.lineHeight);
  putLength(style.letterSpacing);
  putByte(static_cast<uint8_t>(style.display));
  putByte(static_cast<uint8_t>(style.verticalAlign));
  putByte(style.borderEdges);
  putByte(static_cast<uint8_t>(style.textEmphasis));
  putByte(static_cast<uint8_t>(style.fontVariant));
  putByte(static_cast<uint8_t>(style.listStyleType));
  putByte(static_cast<uint8_t>(style.inkMode));
  putByte(style.pageBreaks);
  putByte(style.textFlags);
  for (const uint8_t side : style.borderSides) putByte(side);
  putByte(static_cast<uint8_t>(style.fontFamilyKey & 0xFF));
  putByte(static_cast<uint8_t>(style.fontFamilyKey >> 8));

  uint32_t definedBits = 0;
  if (style.defined.textAlign) definedBits |= 1 << 0;
  if (style.defined.fontStyle) definedBits |= 1 << 1;
  if (style.defined.fontWeight) definedBits |= 1 << 2;
  if (style.defined.textDecoration) definedBits |= 1 << 3;
  if (style.defined.textIndent) definedBits |= 1 << 4;
  if (style.defined.marginTop) definedBits |= 1 << 5;
  if (style.defined.marginBottom) definedBits |= 1 << 6;
  if (style.defined.marginLeft) definedBits |= 1 << 7;
  if (style.defined.marginRight) definedBits |= 1 << 8;
  if (style.defined.paddingTop) definedBits |= 1 << 9;
  if (style.defined.paddingBottom) definedBits |= 1 << 10;
  if (style.defined.paddingLeft) definedBits |= 1 << 11;
  if (style.defined.paddingRight) definedBits |= 1 << 12;
  if (style.defined.imageHeight) definedBits |= 1 << 13;
  if (style.defined.imageWidth) definedBits |= 1 << 14;
  if (style.defined.display) definedBits |= 1 << 15;
  if (style.defined.direction) definedBits |= 1 << 16;
  if (style.defined.verticalAlign) definedBits |= 1 << 17;
  if (style.defined.border) definedBits |= 1 << 18;
  if (style.defined.textEmphasis) definedBits |= 1 << 19;
  if (style.defined.fontVariant) definedBits |= 1 << 20;
  if (style.defined.listStyleType) definedBits |= 1 << 21;
  if (style.defined.fontSize) definedBits |= 1 << 22;
  if (style.defined.inkMode) definedBits |= 1 << 23;
  if (style.defined.pageBreak) definedBits |= 1 << 24;
  if (style.defined.lineHeight) definedBits |= 1 << 25;
  if (style.defined.textTransform) definedBits |= 1 << 26;
  if (style.defined.hyphens) definedBits |= 1 << 27;
  if (style.defined.letterSpacing) definedBits |= 1 << 28;
  if (style.defined.whiteSpace) definedBits |= 1 << 29;
  if (style.defined.fontFamily) definedBits |= 1 << 30;
  memcpy(out + at, &definedBits, sizeof(definedBits));
  at += sizeof(definedBits);

  assert(at == RULE_FIXED_BYTES);
  (void)at;
}

void CssParser::writeRuleRecord(HalFile& file, const uint8_t source, const std::string_view selector,
                                const CssStyle& style) {
  file.write(source);
  const auto selectorLen = static_cast<uint16_t>(selector.size());
  file.write(reinterpret_cast<const uint8_t*>(&selectorLen), sizeof(selectorLen));
  file.write(reinterpret_cast<const uint8_t*>(selector.data()), selectorLen);

  uint8_t wire[RULE_FIXED_BYTES];
  encodeStyleWire(style, wire);
  file.write(wire, sizeof(wire));
}

// See CssParser.h. Runs at every book open in place of a full loadFromCache -- must not
// allocate; a heavy book's rule map (818 rules) is what used to fail here.
bool CssParser::validateCache() const {
  if (cachePath.empty()) return false;

  HalFile file;
  if (!Storage.openFileForRead("CSS", cachePath + rulesCache, file)) return false;

  uint8_t version = 0;
  if (file.read(&version, 1) != 1 || version != CssParser::CSS_CACHE_VERSION) {
    LOG_DBG("CSS", "Cache version mismatch (got %u, expected %u), removing stale cache for rebuild", version,
            CssParser::CSS_CACHE_VERSION);
    file.close();
    invalidateVerticalMemo();
    Storage.remove((cachePath + rulesCache).c_str());
    return false;
  }

  uint16_t ruleCount = 0;
  if (file.read(&ruleCount, sizeof(ruleCount)) != sizeof(ruleCount)) return false;
  StylesheetFilter unusedFilter;
  if (!readStylesheetTable(file, nullptr, unusedFilter)) return false;
  // An empty table is what a book without a stylesheet publishes (endCacheAppend); nothing may
  // follow it.
  if (ruleCount == 0) return file.available() == 0;
  if (ruleCount > MAX_CACHED_RULES) {
    LOG_DBG("CSS", "Invalid cache rule count (%u)", ruleCount);
    return false;
  }

  // source(1) + selectorLen(2), then the selector and RULE_FIXED_BYTES (see writeRuleRecord).
  for (uint16_t i = 0; i < ruleCount; ++i) {
    uint8_t source = 0;
    if (file.read(&source, 1) != 1) return false;
    uint16_t selectorLen = 0;
    if (file.read(&selectorLen, sizeof(selectorLen)) != sizeof(selectorLen)) return false;
    if (selectorLen == 0 || selectorLen > MAX_SELECTOR_LENGTH) {
      LOG_DBG("CSS", "Invalid selector length in cache: %u", selectorLen);
      return false;
    }
    const size_t skip = selectorLen + RULE_FIXED_BYTES;
    if (static_cast<size_t>(file.available()) < skip) {
      LOG_DBG("CSS", "Truncated CSS cache at rule %u/%u", i, ruleCount);
      return false;
    }
    if (!file.seekCur(static_cast<int64_t>(skip))) return false;
  }
  return true;
}

// Stream the on-disk rules cache and collect (selector -> VerticalBlockStyle) for selectors
// with vertical-relevant properties. Unscoped rules and the EBPAJ "v|" scope both apply (the
// "v|" record's fields override the unscoped ones per property); "h|"-scoped rules are the
// horizontal engine's business (resolveStyle). No rule map is materialized.
uint32_t CssParser::blockSelectorHash(const char* s, const size_t len) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < len; i++) {
    h ^= static_cast<uint8_t>(std::tolower(static_cast<unsigned char>(s[i])));
    h *= 16777619u;
  }
  return h == 0 ? 1 : h;  // 0 is the "any tag" / "no class" marker
}

CssParser::VerticalBlockStyle CssParser::verticalBlockStyleOf(const CssStyle& css) {
  const auto emOf = [](const CssLength& l) { return l.unit == CssUnit::Em || l.unit == CssUnit::Rem ? l.value : 0.0f; };
  VerticalBlockStyle vs;
  if (css.defined.marginTop) vs.startEm = emOf(css.marginTop);
  if (css.defined.marginRight) vs.beforeEm = emOf(css.marginRight);
  if (css.defined.marginLeft) vs.afterEm = emOf(css.marginLeft);
  if (css.defined.paddingTop && css.defined.textIndent && emOf(css.textIndent) < 0) {
    vs.hangEm = emOf(css.paddingTop);
  }
  // A negative indent is the hanging form above, not a first-line indent.
  if (css.defined.textIndent) vs.indentEm = std::max(0.0f, emOf(css.textIndent));
  if (css.defined.textAlign && css.textAlign == CssTextAlign::Center) vs.alignCenter = true;
  // text-align: right/end is the foot of a vertical column.
  if (css.defined.textAlign && css.textAlign == CssTextAlign::Right) vs.alignEnd = true;
  if (css.defined.border) vs.borderEdges = CssStyle::edgeMaskOf(css.borderEdges);
  // Resolved as horizontal text resolves it, so %, em, px and keywords mean the same in both layouts.
  if (const float scale = cssFontSizeScale(css); scale > 0) {
    vs.fontScale32 = static_cast<uint8_t>(std::clamp<long>(std::lround(scale * 32), 1, 255));
    vs.fontScaleOfParent = cssFontSizeIsParentRelative(css);
  }
  if (css.defined.fontFamily) vs.fontSlot = bookfonts::slotForFamily(css.fontFamilyKey);
  if (css.hasListStyleType()) vs.listTypePlus1 = static_cast<uint8_t>(static_cast<uint8_t>(css.listStyleType) + 1);
  if (css.hasWhiteSpace()) vs.whiteSpacePlus1 = static_cast<uint8_t>(static_cast<uint8_t>(css.whiteSpace()) + 1);
  if (css.hasFontWeight() && css.fontWeight != CssFontWeight::Inherit) {
    vs.weightPlus1 = static_cast<uint8_t>(static_cast<uint8_t>(css.fontWeight) + 1);
  }
  return vs;
}

bool CssParser::addVerticalRule(std::vector<VerticalBlockRule>& out, std::string_view selector, const CssStyle& css,
                                const size_t maxOut) {
  // Only unscoped and "v|"-scoped selectors feed the vertical engine.
  bool verticalScope = false;
  if (selector.size() >= 2 && selector[1] == '|') {
    if (selector[0] != 'v') return false;
    selector.remove_prefix(2);
    verticalScope = true;
  }
  // Compound selectors (v16+) are skipped: the vertical engine matches a block by its own
  // tag/class alone and tracks no ancestor chain, so it could not honour one -- and keeping
  // them would spend entries of the bounded `out` cap on rules that can never match there.
  if (selector.empty() || selector.find(CssSelector::DESCENDANT_COMBINATOR) != std::string_view::npos ||
      selector.find(CssSelector::CHILD_COMBINATOR) != std::string_view::npos) {
    return false;
  }
  VerticalBlockStyle vs = verticalBlockStyleOf(css);
  // Auto margins along the column place the whole block: both ends centre it, the head alone pushes it to
  // the foot. Only a rule written for vertical text means that (EBPAJ .vrtl .block-align-center / -end);
  // a plain `margin: auto` centres a wrapper horizontally and would otherwise centre whole pages here.
  if (verticalScope && css.defined.marginTop && css.marginTop.unit == CssUnit::Auto) {
    const bool autoFoot = css.defined.marginBottom && css.marginBottom.unit == CssUnit::Auto;
    vs.blockAlign = autoFoot ? VERTICAL_BLOCK_CENTER : VERTICAL_BLOCK_END;
  }
  if (!vs.any()) return false;

  VerticalBlockRule rule;
  rule.style = vs;
  if (selector[0] == '.') {
    rule.classHash = blockSelectorHash(selector.data() + 1, selector.size() - 1);
  } else {
    const size_t dot = selector.find('.');
    rule.tagHash = blockSelectorHash(selector.data(), dot == std::string_view::npos ? selector.size() : dot);
    if (dot != std::string_view::npos) {
      rule.classHash = blockSelectorHash(selector.data() + dot + 1, selector.size() - dot - 1);
    }
  }

  // Merge with an existing entry for the same selector (later record overrides per property).
  for (auto& entry : out) {
    if (entry.tagHash != rule.tagHash || entry.classHash != rule.classHash) continue;
    auto& existing = entry.style;
    if (vs.startEm > 0) existing.startEm = vs.startEm;
    if (vs.beforeEm > 0) existing.beforeEm = vs.beforeEm;
    if (vs.afterEm > 0) existing.afterEm = vs.afterEm;
    if (vs.hangEm > 0) existing.hangEm = vs.hangEm;
    if (vs.alignCenter || vs.alignEnd) {  // a later text-align replaces the earlier one
      existing.alignCenter = vs.alignCenter;
      existing.alignEnd = vs.alignEnd;
    }
    if (vs.blockAlign != 0) existing.blockAlign = vs.blockAlign;
    if (vs.borderEdges != 0) existing.borderEdges = vs.borderEdges;
    if (vs.indentEm >= 0) existing.indentEm = vs.indentEm;
    if (vs.fontSlot != 0) existing.fontSlot = vs.fontSlot;
    if (vs.listTypePlus1 != 0) existing.listTypePlus1 = vs.listTypePlus1;
    if (vs.whiteSpacePlus1 != 0) existing.whiteSpacePlus1 = vs.whiteSpacePlus1;
    if (vs.weightPlus1 != 0) existing.weightPlus1 = vs.weightPlus1;
    if (vs.fontScale32 != 0) {
      existing.fontScale32 = vs.fontScale32;
      existing.fontScaleOfParent = vs.fontScaleOfParent;
    }
    return true;
  }
  // Within the capacity the caller reserved: growing it would need room for two copies. When full, the last
  // rule that only sets font-weight makes room for any other rule; erasing it keeps the order of the rest.
  if (out.size() >= std::min(maxOut, out.capacity())) {
    if (vs.weightOnly()) return true;
    const auto weightOnly =
        std::find_if(out.rbegin(), out.rend(), [](const VerticalBlockRule& entry) { return entry.style.weightOnly(); });
    if (weightOnly == out.rend()) return true;
    out.erase(std::next(weightOnly).base());
  }
  out.push_back(rule);
  return true;
}

bool CssParser::extractStyleBlocks(const std::string& htmlPath, const std::string& cssPath, bool* scannedWhole) {
  if (scannedWhole) *scannedWhole = false;
  HalFile in;
  if (!Storage.openFileForRead("CSS", htmlPath, in)) return false;
  HalFile out;
  bool opened = false;
  size_t written = 0;
  // A small state machine over the stream: outside, inside a <style ...> start tag, or in its body.
  static constexpr char OPEN[] = "<style";
  static constexpr char CLOSE[] = "</style";
  enum class State : uint8_t { Outside, StartTag, Body } state = State::Outside;
  size_t match = 0;  // how much of OPEN / CLOSE the bytes so far have matched
  char pending[sizeof(CLOSE)];
  // One SD read per 4 KB instead of per 256 bytes: the whole chapter is scanned on every build.
  uint8_t smallBuf[256];
  auto bigBuf = makeUniqueNoThrow<uint8_t[]>(4096);
  uint8_t* buf = bigBuf ? bigBuf.get() : smallBuf;
  const size_t bufSize = bigBuf ? 4096 : sizeof(smallBuf);
  int n;
  while ((n = in.read(buf, bufSize)) > 0) {
    for (int i = 0; i < n; i++) {
      const char c = static_cast<char>(buf[i]);
      const char lower = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
      if (state == State::Outside) {
        if (lower == OPEN[match]) {
          if (++match == sizeof(OPEN) - 1) {
            state = State::StartTag;
            match = 0;
          }
        } else {
          match = lower == OPEN[0] ? 1 : 0;
        }
      } else if (state == State::StartTag) {
        if (c == '>') state = State::Body;
      } else {
        // Hold back what might begin </style; write it out once it turns out not to.
        if (lower == CLOSE[match]) {
          pending[match++] = c;
          if (match == sizeof(CLOSE) - 1) {
            state = State::Outside;
            match = 0;
            if (opened && out.write(reinterpret_cast<const uint8_t*>("\n"), 1) == 1) written++;
          }
          continue;
        }
        if (!opened) {
          if (!Storage.openFileForWrite("CSS", cssPath, out)) return false;
          opened = true;
        }
        if (written + match + 1 > MAX_CHAPTER_STYLE_BYTES) {
          LOG_ERR("CSS", "Chapter <style> past %u bytes; the rest is not applied",
                  static_cast<unsigned>(MAX_CHAPTER_STYLE_BYTES));
          return written > 0;
        }
        if (match > 0) {
          out.write(reinterpret_cast<const uint8_t*>(pending), match);
          written += match;
          match = 0;
          if (lower == CLOSE[0]) {
            pending[match++] = c;
            continue;
          }
        }
        out.write(reinterpret_cast<const uint8_t*>(&c), 1);
        written++;
      }
    }
  }
  if (scannedWhole) *scannedWhole = n == 0;
  return written > 0;
}

bool CssParser::loadStyleBlocks(const std::string& htmlPath) {
  const std::string tmp = cachePath + "/.chapter.css";
  if (!extractStyleBlocks(htmlPath, tmp)) {
    Storage.remove(tmp.c_str());
    return false;
  }
  HalFile file;
  const bool ok = Storage.openFileForRead("CSS", tmp, file) && loadFromStream(file);
  file.close();
  Storage.remove(tmp.c_str());
  return ok;
}

size_t CssParser::appendChapterVerticalStyles(const std::string& htmlPath, std::vector<VerticalBlockRule>& out) {
  const uint64_t fontStamp = bookfonts::slotStamp();
  if (htmlPath == chapterWithoutStyles_ && fontStamp == chapterWithoutStylesFontStamp_) return 0;
  chapterWithoutStyles_.clear();
  clear();
  const std::string tmp = cachePath + "/.chapter.css";
  bool scannedWhole = false;
  const bool found = extractStyleBlocks(htmlPath, tmp, &scannedWhole);
  if (!found) {
    Storage.remove(tmp.c_str());
    // Only a scan that read the whole file proves there is nothing; a read error must retry.
    if (scannedWhole) {
      chapterWithoutStyles_ = htmlPath;
      chapterWithoutStylesFontStamp_ = fontStamp;
    }
    releasePools();
    return 0;
  }
  HalFile file;
  const bool loaded = Storage.openFileForRead("CSS", tmp, file) && loadFromStream(file);
  file.close();
  Storage.remove(tmp.c_str());
  if (!loaded) {
    releasePools();
    return 0;
  }
  const size_t before = out.size();
  const auto order = sourceOrder();
  bool anyVertical = false;
  for (uint16_t i = 0; i < entryCount_; ++i) {
    const uint16_t entry = order ? order[i] : i;
    anyVertical = addVerticalRule(out, selectorAt(entry), styleAt(entry)) || anyVertical;
  }
  releasePools();
  const size_t added = out.size() - before;
  // Its <style> blocks hold nothing the vertical engine reads, which a later build would only find
  // again.
  if (!anyVertical) {
    chapterWithoutStyles_ = htmlPath;
    chapterWithoutStylesFontStamp_ = fontStamp;
  }
  return added;
}

size_t CssParser::collectVerticalStyles(std::vector<VerticalBlockRule>& out, const size_t maxOut,
                                        const StylesheetFilter* stylesheets) const {
  out.clear();
  // Reserve the bounded worst case once. Without it the vector doubles its way to maxOut
  // (1, 2, 4 ... 256), and every step is an allocate-copy-free that both churns the heap and
  // raises the peak to ~1.5x the final table. Checked here, right before the reserve: reserve()
  // aborts under -fno-exceptions, and the caller's earlier check does not see what was allocated
  // since. The caller tells this refusal apart by the capacity it left.
  if (out.capacity() < maxOut) {
    if (ESP.getMaxAllocHeap() < maxOut * sizeof(VerticalBlockRule) + 1024) return 0;
    out.reserve(maxOut);
  }

  if (cachePath.empty()) return 0;

  static_assert(std::is_trivially_copyable_v<VerticalBlockRule>);
  VerticalStylesKey key;
  key.all = stylesheets == nullptr || stylesheets->all;
  key.linked = key.all ? 0 : stylesheets->linked;
  key.fontStamp = bookfonts::slotStamp();
  key.maxOut = static_cast<uint16_t>(maxOut);
#ifdef BOARD_HAS_PSRAM
  auto& memo = verticalMemo_;
  if (memo.rules && memo.key == key) {
    out.resize(memo.count);
    memcpy(out.data(), memo.rules.get(), memo.count * sizeof(VerticalBlockRule));
    LOG_DBG("CSS", "Vertical styles reused: %u selectors", static_cast<unsigned>(memo.count));
    return out.size();
  }
#endif

  HalFile file;
  if (!Storage.openFileForRead("CSS", cachePath + rulesCache, file)) return 0;
  const size_t rulesSize = file.size();
  if (loadVerticalStyles(key, rulesSize, out)) {
#ifdef BOARD_HAS_PSRAM
    rememberVerticalStyles(key, out);
#endif
    LOG_DBG("CSS", "Vertical styles from css_vstyles.cache: %u selectors", static_cast<unsigned>(out.size()));
    return out.size();
  }

  uint8_t version = 0;
  if (file.read(&version, 1) != 1 || version != CssParser::CSS_CACHE_VERSION) return 0;
  uint16_t ruleCount = 0;
  if (file.read(&ruleCount, sizeof(ruleCount)) != sizeof(ruleCount)) return 0;
  if (ruleCount > MAX_CACHED_RULES) return 0;
  StylesheetFilter applied;
  if (!readStylesheetTable(file, stylesheets, applied)) return 0;
  // A narrowed request that comes back as "every stylesheet" ran short of heap for the import masks.
  const bool filterHeapShort = applied.all && stylesheets != nullptr && !stylesheets->all;

  std::string selector;
  uint16_t i = 0;
  // Read to the end even once the table is full: a later rule can still take the place of a weight-only one.
  for (; i < ruleCount; i++) {
    uint8_t source = 0;
    if (file.read(&source, 1) != 1) break;
    uint16_t selectorLen = 0;
    if (file.read(&selectorLen, sizeof(selectorLen)) != sizeof(selectorLen)) break;
    if (selectorLen == 0 || selectorLen > MAX_SELECTOR_LENGTH) break;
    selector.resize(selectorLen);
    if (file.read(selector.data(), selectorLen) != selectorLen) break;

    uint8_t enums[CSS_LEADING_ENUM_BYTES];  // textAlign, fontStyle, fontWeight, textDecoration, direction
    if (file.read(enums, CSS_LEADING_ENUM_BYTES) != CSS_LEADING_ENUM_BYTES) break;
    struct RawLen {
      float v;
      uint8_t u;
    } lens[CSS_LENGTH_FIELD_COUNT];  // textIndent, mT..mR, pT..pR, imgH, imgW, fontSize, lineHeight, letterSpacing
    bool lenOk = true;
    for (auto& l : lens) {
      if (file.read(&l.v, sizeof(float)) != sizeof(float) || file.read(&l.u, 1) != 1) {
        lenOk = false;
        break;
      }
    }
    if (!lenOk) break;
    uint8_t displayVal, verticalAlignVal, borderVal;
    uint8_t emphasisVal, variantVal, listTypeVal;  // v11 record tail; the vertical engine takes the list type only
    // inkMode (v14) is read only to keep the stream aligned -- the vertical engine paints no
    // block backgrounds, so a panel there would be a new feature, not a regression to avoid.
    // (font-size is lens[11]. line-height is lens[12] and is skipped: a column's advance is the
    // text's own cell, not a leading.)
    // pageBreaks (v15) is likewise read for alignment only: the vertical engine paginates
    // columns through its own layout path, so honouring breaks there is new work, not a
    // regression this has to avoid.
    // Of textFlags (v18) only white-space: text-transform is applied to the horizontal parser's word buffer
    // long before this cache is streamed, and hyphenation never runs on Japanese text at all.
    // (letter-spacing is lens[13], skipped like the two lengths above: a column advances by a
    // cell grid, so a per-glyph tracking delta has no meaning there.)
    uint8_t inkModeVal, pageBreaksVal, textFlagsVal;
    uint8_t sidesVal[4];  // per-side border specs (v26): the vertical engine draws the summary only
    uint8_t familyVal[2];
    uint32_t definedBits = 0;
    if (file.read(&displayVal, 1) != 1 || file.read(&verticalAlignVal, 1) != 1 || file.read(&borderVal, 1) != 1 ||
        file.read(&emphasisVal, 1) != 1 || file.read(&variantVal, 1) != 1 || file.read(&listTypeVal, 1) != 1 ||
        file.read(&inkModeVal, 1) != 1 || file.read(&pageBreaksVal, 1) != 1 || file.read(&textFlagsVal, 1) != 1 ||
        file.read(sidesVal, sizeof(sidesVal)) != sizeof(sidesVal) ||
        file.read(familyVal, sizeof(familyVal)) != sizeof(familyVal) ||
        file.read(&definedBits, sizeof(definedBits)) != sizeof(definedBits)) {
      break;
    }
    // Read in full first: skipping must leave the stream at the next record.
    if (!applied.allows(source)) continue;

    // Only what the vertical engine reads, as a style: see verticalBlockStyleOf().
    CssStyle css;
    const auto lengthOf = [](const RawLen& l) { return CssLength{l.v, static_cast<CssUnit>(l.u)}; };
    css.textAlign = static_cast<CssTextAlign>(enums[0]);
    css.defined.textAlign = (definedBits & (1u << 0)) != 0;
    css.fontWeight = static_cast<CssFontWeight>(enums[2]);
    css.defined.fontWeight = (definedBits & (1u << 2)) != 0;
    css.textIndent = lengthOf(lens[0]);
    css.defined.textIndent = (definedBits & (1u << 4)) != 0;
    css.marginTop = lengthOf(lens[1]);
    css.defined.marginTop = (definedBits & (1u << 5)) != 0;
    css.marginBottom = lengthOf(lens[2]);
    css.defined.marginBottom = (definedBits & (1u << 6)) != 0;
    css.marginLeft = lengthOf(lens[3]);
    css.defined.marginLeft = (definedBits & (1u << 7)) != 0;
    css.marginRight = lengthOf(lens[4]);
    css.defined.marginRight = (definedBits & (1u << 8)) != 0;
    css.paddingTop = lengthOf(lens[5]);
    css.defined.paddingTop = (definedBits & (1u << 9)) != 0;
    css.borderEdges = borderVal;
    css.defined.border = (definedBits & (1u << 18)) != 0;
    css.listStyleType = static_cast<CssListStyleType>(listTypeVal);
    css.defined.listStyleType = (definedBits & (1u << 21)) != 0;
    css.fontSize = lengthOf(lens[11]);
    css.defined.fontSize = (definedBits & (1u << 22)) != 0;
    css.fontFamilyKey = static_cast<uint16_t>(familyVal[0] | familyVal[1] << 8);
    css.defined.fontFamily = (definedBits & (1u << 30)) != 0;
    css.textFlags = static_cast<uint8_t>(textFlagsVal & CSS_WHITE_SPACE_MASK);
    css.defined.whiteSpace = (definedBits & (1u << 29)) != 0;
    addVerticalRule(out, selector, css, maxOut);
  }
  if (out.size() >= maxOut) {
    LOG_ERR("CSS", "collectVerticalStyles hit the %u-entry cap; rules that only set font-weight gave way first",
            static_cast<unsigned>(maxOut));
  }
  // Only a whole read is kept: a read error stops the loop before the last record.
  const bool complete = i == ruleCount;
  if (complete && !filterHeapShort) {
    file.close();
    saveVerticalStyles(key, rulesSize, out);
#ifdef BOARD_HAS_PSRAM
    rememberVerticalStyles(key, out);
#endif
  }
  return out.size();
}

#ifdef BOARD_HAS_PSRAM
void CssParser::rememberVerticalStyles(const VerticalStylesKey& key,
                                       const std::vector<VerticalBlockRule>& rules) const {
  auto& memo = verticalMemo_;
  memo.rules.reset();
  if (rules.empty()) return;
  memo.rules = HalMemory::allocatePsram(rules.size() * sizeof(VerticalBlockRule));
  if (!memo.rules) return;
  memcpy(memo.rules.get(), rules.data(), rules.size() * sizeof(VerticalBlockRule));
  memo.count = static_cast<uint16_t>(rules.size());
  memo.key = key;
}
#endif

void CssParser::invalidateVerticalMemo() const {
#ifdef BOARD_HAS_PSRAM
  verticalMemo_.rules.reset();
#endif
  chapterWithoutStyles_.clear();
  if (cachePath.empty()) return;
  const std::string path = cachePath + verticalStylesCache;
  if (Storage.exists(path.c_str())) Storage.remove(path.c_str());
}

// css_vstyles.cache: u8 version, u32 size of css_rules.cache when written, then entries to EOF:
// u16 maxOut, u8 all, u64 linked, u64 font stamp, u16 count, count x VerticalBlockRule (raw).
namespace {
struct VerticalStylesEntryHeader {
  uint16_t maxOut;
  uint8_t all;
  uint64_t linked;
  uint64_t fontStamp;
  uint16_t count;
};
bool readEntryHeader(HalFile& file, VerticalStylesEntryHeader& h) {
  return file.read(&h.maxOut, 2) == 2 && file.read(&h.all, 1) == 1 && file.read(&h.linked, 8) == 8 &&
         file.read(&h.fontStamp, 8) == 8 && file.read(&h.count, 2) == 2;
}
}  // namespace

bool CssParser::loadVerticalStyles(const VerticalStylesKey& key, const size_t rulesSize,
                                   std::vector<VerticalBlockRule>& out) const {
  HalFile file;
  if (!Storage.openFileForRead("CSS", cachePath + verticalStylesCache, file)) return false;
  uint8_t version = 0;
  uint32_t storedRulesSize = 0;
  if (file.read(&version, 1) != 1 || version != VSTYLES_CACHE_VERSION ||
      file.read(&storedRulesSize, sizeof(storedRulesSize)) != sizeof(storedRulesSize) || storedRulesSize != rulesSize) {
    return false;
  }
  for (uint8_t entry = 0; entry < VSTYLES_MAX_ENTRIES; ++entry) {
    VerticalStylesEntryHeader h{};
    if (!readEntryHeader(file, h) || h.count > h.maxOut) return false;
    const size_t bytes = static_cast<size_t>(h.count) * sizeof(VerticalBlockRule);
    const VerticalStylesKey stored{h.linked, h.fontStamp, h.maxOut, h.all != 0};
    if (!(stored == key)) {
      if (!file.seekCur(bytes)) return false;
      continue;
    }
    if (out.capacity() < h.count) return false;
    out.resize(h.count);
    if (bytes > 0 && static_cast<size_t>(file.read(out.data(), bytes)) != bytes) {
      out.clear();
      return false;
    }
    return true;
  }
  return false;
}

void CssParser::saveVerticalStyles(const VerticalStylesKey& key, const size_t rulesSize,
                                   const std::vector<VerticalBlockRule>& rules) const {
  const std::string path = cachePath + verticalStylesCache;
  // Append while there is room for another stylesheet filter, else start the file over.
  uint8_t entries = 0;
  bool reusable = false;
  {
    HalFile file;
    uint8_t version = 0;
    uint32_t storedRulesSize = 0;
    if (Storage.openFileForRead("CSS", path, file) && file.read(&version, 1) == 1 && version == VSTYLES_CACHE_VERSION &&
        file.read(&storedRulesSize, 4) == 4 && storedRulesSize == rulesSize) {
      reusable = true;
      VerticalStylesEntryHeader h{};
      while (entries < VSTYLES_MAX_ENTRIES && readEntryHeader(file, h) &&
             file.seekCur(static_cast<size_t>(h.count) * sizeof(VerticalBlockRule))) {
        ++entries;
      }
    }
  }
  HalFile file;
  const bool append = reusable && entries < VSTYLES_MAX_ENTRIES;
  if (append ? !Storage.openFileForAppend("CSS", path.c_str(), file) : !Storage.openFileForWrite("CSS", path, file)) {
    return;
  }
  bool ok = true;
  if (!append) {
    const uint32_t size32 = static_cast<uint32_t>(rulesSize);
    ok = file.write(&VSTYLES_CACHE_VERSION, 1) == 1 && file.write(&size32, 4) == 4;
  }
  const uint8_t all = key.all ? 1 : 0;
  const auto count = static_cast<uint16_t>(rules.size());
  const size_t bytes = rules.size() * sizeof(VerticalBlockRule);
  ok = ok && file.write(&key.maxOut, 2) == 2 && file.write(&all, 1) == 1 && file.write(&key.linked, 8) == 8 &&
       file.write(&key.fontStamp, 8) == 8 && file.write(&count, 2) == 2 &&
       (bytes == 0 || file.write(rules.data(), bytes) == bytes);
  if (!ok) {
    // A torn entry would read as garbage: drop the whole file, the next build collects again.
    file.close();
    Storage.remove(path.c_str());
  }
}

bool CssParser::beginCacheAppend(const std::vector<std::string>* sources, const uint8_t* aliases) {
  appendedRuleCount_ = 0;
  cacheAppendActive_ = false;
  currentSource_ = SOURCE_UNKNOWN;
  fontFaces_.clear();
  if (cachePath.empty()) return false;
  if (!Storage.openFileForWrite("CSS", cachePath + rulesCacheTmp, cacheAppendFile_)) return false;
  cacheAppendFile_.write(CssParser::CSS_CACHE_VERSION);
  // Rule-count placeholder; patched by endCacheAppend (write mode is O_RDWR, not append, so the
  // seek-back write lands in place -- same pattern as VerticalSection's header patch).
  const uint16_t placeholder = 0;
  cacheAppendFile_.write(reinterpret_cast<const uint8_t*>(&placeholder), sizeof(placeholder));
  // Stylesheet table: count, then per stylesheet its alias and its path.
  const size_t count = sources ? std::min(sources->size(), StylesheetFilter::MAX_TRACKED) : 0;
  cacheAppendFile_.write(static_cast<uint8_t>(count));
  size_t written = sizeof(uint8_t) + sizeof(placeholder) + sizeof(uint8_t);  // version, rule count, count
  for (size_t i = 0; i < count; ++i) {
    const std::string& path = (*sources)[i];
    const auto pathLen = static_cast<uint16_t>(std::min<size_t>(path.size(), MAX_SELECTOR_LENGTH));
    written += sizeof(uint8_t) + sizeof(pathLen) + pathLen;
    cacheAppendFile_.write(aliases && aliases[i] < count ? aliases[i] : static_cast<uint8_t>(i));
    cacheAppendFile_.write(reinterpret_cast<const uint8_t*>(&pathLen), sizeof(pathLen));
    cacheAppendFile_.write(reinterpret_cast<const uint8_t*>(path.data()), pathLen);
  }
  // Imports block, one mask per stylesheet: zeros now, patched by endCacheAppend.
  importsOffset_ = written;
  const uint64_t noImports = 0;
  for (size_t i = 0; i < count; ++i) {
    cacheAppendFile_.write(reinterpret_cast<const uint8_t*>(&noImports), sizeof(noImports));
  }
  appendSources_ = sources;
  appendSourceCount_ = static_cast<uint8_t>(count);
  appendImports_.reset();
  if (count > 0) {
    appendImports_ = makeUniqueNoThrow<uint64_t[]>(count);
    if (!appendImports_) {
      // A cache written without them would record "imports nothing" for good; parse uncached and
      // retry the cache on the next open instead.
      LOG_ERR("CSS", "OOM: %u import masks; not caching", static_cast<unsigned>(count));
      cacheAppendFile_.close();
      Storage.remove((cachePath + rulesCacheTmp).c_str());
      appendSources_ = nullptr;
      appendSourceCount_ = 0;
      return false;
    }
    for (size_t i = 0; i < count; ++i) appendImports_[i] = 0;
  }
  cacheAppendActive_ = true;
  return true;
}

void CssParser::recordImport(const std::string_view target) {
  if (!cacheAppendActive_ || !appendImports_ || !appendSources_ || currentSource_ >= appendSourceCount_) return;
  const std::string resolved = resolveImportPath((*appendSources_)[currentSource_], target);
  for (uint8_t i = 0; i < appendSourceCount_; ++i) {
    if ((*appendSources_)[i] == resolved) {
      appendImports_[currentSource_] |= uint64_t{1} << i;
      return;
    }
  }
  LOG_DBG("CSS", "@import %.*s not among the book's stylesheets", static_cast<int>(target.size()), target.data());
}

namespace {
constexpr uint8_t FONT_FACES_CACHE_VERSION = 1;

std::string_view trimCss(std::string_view v) {
  while (!v.empty() && isAsciiWhitespace(v.front())) v.remove_prefix(1);
  while (!v.empty() && isAsciiWhitespace(v.back())) v.remove_suffix(1);
  return v;
}

std::string_view unquoteCss(std::string_view v) {
  v = trimCss(v);
  if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front()) {
    v = v.substr(1, v.size() - 2);
  }
  return v;
}

bool containsAscii(std::string_view haystack, std::string_view lowerNeedle) {
  if (lowerNeedle.size() > haystack.size()) return false;
  for (size_t i = 0; i + lowerNeedle.size() <= haystack.size(); ++i) {
    if (iequalsAscii(haystack.substr(i, lowerNeedle.size()), lowerNeedle)) return true;
  }
  return false;
}

// The first url() in a src list that FreeType can open: TrueType or OpenType, not WOFF/WOFF2.
std::string_view firstUsableFontUrl(std::string_view src) {
  while (!src.empty()) {
    const size_t comma = src.find(',');
    const std::string_view item = src.substr(0, comma);
    const size_t open = item.find("url(");
    if (open != std::string_view::npos) {
      const size_t close = item.find(')', open);
      const std::string_view url = unquoteCss(
          item.substr(open + 4, close == std::string_view::npos ? std::string_view::npos : close - open - 4));
      const bool woff = containsAscii(url, ".woff") || containsAscii(item, "format(\"woff") ||
                        containsAscii(item, "format('woff") || containsAscii(item, "format(woff");
      if (!url.empty() && !woff && !containsAscii(url, "data:")) return url;
    }
    if (comma == std::string_view::npos) break;
    src.remove_prefix(comma + 1);
  }
  return {};
}
}  // namespace

void CssParser::recordFontFace(const std::string_view body) {
  if (!cacheAppendActive_ || fontFaces_.size() >= MAX_FONT_FACES) return;
  FontFaceRule rule;
  std::string_view url;
  std::string_view rest = body;
  while (!rest.empty()) {
    const size_t semi = rest.find(';');
    const std::string_view decl = rest.substr(0, semi);
    const size_t colon = decl.find(':');
    if (colon != std::string_view::npos) {
      const std::string_view name = trimCss(decl.substr(0, colon));
      const std::string_view value = trimCss(decl.substr(colon + 1));
      if (iequalsAscii(name, "font-family")) {
        rule.familyKey = fontFamilyKeyOf(value);
      } else if (iequalsAscii(name, "src")) {
        url = firstUsableFontUrl(value);
      } else if (iequalsAscii(name, "font-weight")) {
        rule.bold = iequalsAscii(value, "bold") || iequalsAscii(value, "bolder") ||
                    (!value.empty() && value.front() >= '6' && value.front() <= '9' && value.size() == 3);
      } else if (iequalsAscii(name, "font-style")) {
        rule.italic = iequalsAscii(value, "italic") || containsAscii(value, "oblique");
      }
    }
    if (semi == std::string_view::npos) break;
    rest.remove_prefix(semi + 1);
  }
  if (rule.familyKey == 0 || url.empty()) return;
  const std::string sheet =
      appendSources_ && currentSource_ < appendSourceCount_ ? (*appendSources_)[currentSource_] : std::string();
  rule.href = resolveImportPath(sheet, url);
  for (const auto& existing : fontFaces_) {
    if (existing.familyKey == rule.familyKey && existing.bold == rule.bold && existing.italic == rule.italic) return;
  }
  if (fontFaces_.capacity() == 0) fontFaces_.reserve(MAX_FONT_FACES);
  LOG_DBG("CSS", "@font-face %04x%s%s -> %s", rule.familyKey, rule.bold ? " bold" : "", rule.italic ? " italic" : "",
          rule.href.c_str());
  fontFaces_.push_back(std::move(rule));
}

bool CssParser::saveFontFaces() const {
  const std::string path = cachePath + fontFacesCache;
  if (fontFaces_.empty()) {
    if (Storage.exists(path.c_str())) Storage.remove(path.c_str());
    return true;
  }
  HalFile file;
  if (!Storage.openFileForWrite("CSS", path, file)) return false;
  bool ok = file.write(FONT_FACES_CACHE_VERSION) == 1 && file.write(static_cast<uint8_t>(fontFaces_.size())) == 1;
  for (const auto& face : fontFaces_) {
    const uint8_t flags = (face.bold ? 1 : 0) | (face.italic ? 2 : 0);
    const auto len = static_cast<uint16_t>(std::min<size_t>(face.href.size(), MAX_SELECTOR_LENGTH));
    ok = ok &&
         file.write(reinterpret_cast<const uint8_t*>(&face.familyKey), sizeof(face.familyKey)) ==
             sizeof(face.familyKey) &&
         file.write(flags) == 1 && file.write(reinterpret_cast<const uint8_t*>(&len), sizeof(len)) == sizeof(len) &&
         file.write(reinterpret_cast<const uint8_t*>(face.href.data()), len) == len;
  }
  file.close();
  if (!ok) Storage.remove(path.c_str());
  return ok;
}

std::vector<CssParser::FontFaceRule> CssParser::loadFontFaces(const std::string& bookCachePath) {
  std::vector<FontFaceRule> faces;
  HalFile file;
  if (!Storage.exists((bookCachePath + fontFacesCache).c_str()) ||
      !Storage.openFileForRead("CSS", bookCachePath + fontFacesCache, file)) {
    return faces;
  }
  uint8_t version = 0;
  uint8_t count = 0;
  if (file.read(&version, 1) != 1 || version != FONT_FACES_CACHE_VERSION || file.read(&count, 1) != 1 ||
      count > MAX_FONT_FACES) {
    return faces;
  }
  faces.reserve(count);
  for (uint8_t i = 0; i < count; ++i) {
    FontFaceRule face;
    uint8_t flags = 0;
    uint16_t len = 0;
    if (file.read(&face.familyKey, sizeof(face.familyKey)) != sizeof(face.familyKey) || file.read(&flags, 1) != 1 ||
        file.read(&len, sizeof(len)) != sizeof(len) || len == 0 || len > MAX_SELECTOR_LENGTH) {
      faces.clear();
      return faces;
    }
    face.href.resize(len);
    if (file.read(reinterpret_cast<uint8_t*>(face.href.data()), len) != len) {
      faces.clear();
      return faces;
    }
    face.bold = (flags & 1) != 0;
    face.italic = (flags & 2) != 0;
    faces.push_back(std::move(face));
  }
  return faces;
}

bool CssParser::readStylesheetTable(HalFile& file, const StylesheetFilter* requested, StylesheetFilter& effective,
                                    bool* heapShort) {
  uint8_t count = 0;
  if (file.read(&count, 1) != 1 || count > StylesheetFilter::MAX_TRACKED) return false;
  uint8_t aliases[StylesheetFilter::MAX_TRACKED];
  for (uint8_t i = 0; i < count; ++i) {
    uint16_t pathLen = 0;
    if (file.read(&aliases[i], 1) != 1 || file.read(&pathLen, sizeof(pathLen)) != sizeof(pathLen) ||
        pathLen > MAX_SELECTOR_LENGTH || !file.seekCur(pathLen)) {
      return false;
    }
  }
  effective = StylesheetFilter{};
  if (requested == nullptr || requested->all) {
    return file.seekCur(static_cast<int64_t>(count) * static_cast<int64_t>(sizeof(uint64_t)));
  }
  // Heap, not stack: 64 masks are twice this function's stack budget.
  std::unique_ptr<uint64_t[]> imports = count > 0 ? makeUniqueNoThrow<uint64_t[]>(count) : nullptr;
  if (count > 0 && !imports) {
    LOG_ERR("CSS", "OOM: %u import masks", count);
    if (heapShort) {
      *heapShort = true;
      return false;
    }
    // No way to report it: apply every stylesheet, the same fallback stylesheetFilterFor uses.
    return file.seekCur(static_cast<int64_t>(count) * static_cast<int64_t>(sizeof(uint64_t)));
  }
  for (uint8_t i = 0; i < count; ++i) {
    if (file.read(&imports[i], sizeof(uint64_t)) != sizeof(uint64_t)) return false;
  }
  effective.all = false;
  // A linked sheet brings in what it @imports, and so on down the chain. A copy shares its
  // original's imports, since only the original was parsed.
  uint64_t linked = requested->linked;
  for (uint8_t pass = 0; pass < count; ++pass) {
    uint64_t grown = linked;
    for (uint8_t i = 0; i < count; ++i) {
      if (((linked >> i) & 1u) == 0) continue;
      grown |= imports[i];
      if (aliases[i] < count) grown |= imports[aliases[i]];
    }
    if (grown == linked) break;
    linked = grown;
  }
  for (size_t i = 0; i < StylesheetFilter::MAX_TRACKED; ++i) {
    if (((linked >> i) & 1u) == 0) continue;
    effective.link(i);
    if (i < count) effective.link(aliases[i]);
  }
  return true;
}

CssParser::StylesheetFilter CssParser::stylesheetFilterFor(const std::vector<std::string>& linkedPaths) const {
  StylesheetFilter filter;
  if (linkedPaths.empty() || cachePath.empty()) return filter;
  HalFile file;
  if (!Storage.openFileForRead("CSS", cachePath + rulesCache, file)) return filter;
  uint8_t version = 0;
  uint16_t ruleCount = 0;
  uint8_t count = 0;
  if (file.read(&version, 1) != 1 || version != CSS_CACHE_VERSION ||
      file.read(&ruleCount, sizeof(ruleCount)) != sizeof(ruleCount) || file.read(&count, 1) != 1 ||
      count > StylesheetFilter::MAX_TRACKED) {
    return filter;
  }
  // Heap, not stack: a full-length path is the project's whole stack budget for one function.
  auto path = makeUniqueNoThrow<char[]>(MAX_SELECTOR_LENGTH);
  if (!path) {
    LOG_ERR("CSS", "OOM: %u bytes for stylesheet paths; applying all", static_cast<unsigned>(MAX_SELECTOR_LENGTH));
    return filter;
  }
  StylesheetFilter matched;
  for (uint8_t i = 0; i < count; ++i) {
    uint8_t alias = 0;
    uint16_t pathLen = 0;
    if (file.read(&alias, 1) != 1 || file.read(&pathLen, sizeof(pathLen)) != sizeof(pathLen) ||
        pathLen > MAX_SELECTOR_LENGTH || file.read(reinterpret_cast<uint8_t*>(path.get()), pathLen) != pathLen) {
      return filter;
    }
    const std::string_view stored(path.get(), pathLen);
    if (std::any_of(linkedPaths.begin(), linkedPaths.end(),
                    [&stored](const std::string& linked) { return linked == stored; })) {
      matched.link(i);
    }
  }
  // Nothing resolved: more likely a path this resolver gets wrong than a chapter that really
  // wants no styling, so keep the old book-wide behaviour rather than strip the chapter bare.
  if (matched.all) {
    LOG_DBG("CSS", "No linked stylesheet matched the book's %u; applying all", static_cast<unsigned>(count));
    return filter;
  }
  return matched;
}

// Entry indices sorted by selector-pool position (source order). Null on OOM: the caller then
// writes in selector order, which only loses tie-breaking, never rules.
std::unique_ptr<uint16_t[]> CssParser::sourceOrder() const {
  auto order = makeUniqueNoThrow<uint16_t[]>(entryCount_ > 0 ? entryCount_ : 1);
  if (!order) {
    LOG_ERR("CSS", "OOM: source order for %u rules", static_cast<unsigned>(entryCount_));
    return order;
  }
  for (uint16_t i = 0; i < entryCount_; ++i) order[i] = i;
  const SelectorEntry* entries = entries_.get();
  std::sort(order.get(), order.get() + entryCount_,
            [entries](const uint16_t a, const uint16_t b) { return entries[a].offset < entries[b].offset; });
  return order;
}

bool CssParser::appendRulesToCache() {
  if (!cacheAppendActive_) return false;
  const auto order = sourceOrder();
  for (uint16_t i = 0; i < entryCount_; ++i) {
    if (appendedRuleCount_ >= MAX_CACHED_RULES) {
      LOG_DBG("CSS", "Reached max cached rules limit (%zu), dropping remainder", MAX_CACHED_RULES);
      break;
    }
    const uint16_t entry = order ? order[i] : i;
    writeRuleRecord(cacheAppendFile_, currentSource_, selectorAt(entry), styleAt(entry));
    ++appendedRuleCount_;
  }
  return true;
}

bool CssParser::endCacheAppend(const bool discard) {
  if (!cacheAppendActive_) return false;
  cacheAppendActive_ = false;
  auto imports = std::move(appendImports_);
  const uint8_t importCount = appendSourceCount_;
  appendSources_ = nullptr;
  appendSourceCount_ = 0;
  // Every failure path drops only the half-written temp file. Whatever rulesCache already held
  // stays where it is: a partial parse is "could not produce it now", not "there is nothing to
  // produce", so it must not take a good cache down with it. A complete parse that found no
  // rules IS "nothing to produce": it is published as an empty table, or a book without a
  // stylesheet would re-parse on every open and fail every section's cache load.
  if (discard) {
    cacheAppendFile_.close();
    Storage.remove((cachePath + rulesCacheTmp).c_str());
    return false;
  }
  if (imports && importCount > 0 &&
      (!cacheAppendFile_.seek(importsOffset_) ||
       cacheAppendFile_.write(reinterpret_cast<const uint8_t*>(imports.get()), importCount * sizeof(uint64_t)) !=
           importCount * sizeof(uint64_t))) {
    cacheAppendFile_.close();
    Storage.remove((cachePath + rulesCacheTmp).c_str());
    return false;
  }
  if (!cacheAppendFile_.seek(1)) {  // patch the rule-count placeholder after the version byte
    cacheAppendFile_.close();
    Storage.remove((cachePath + rulesCacheTmp).c_str());
    return false;
  }
  cacheAppendFile_.write(reinterpret_cast<const uint8_t*>(&appendedRuleCount_), sizeof(appendedRuleCount_));
  cacheAppendFile_.close();  // must close before renaming over the live path
  // Written before the rules are published: a rules cache without its @font-face table would stop
  // the next open from parsing again, and the book's fonts would be lost for good.
  if (!saveFontFaces()) {
    LOG_ERR("CSS", "Failed to save @font-face table; removing temp");
    Storage.remove((cachePath + rulesCacheTmp).c_str());
    return false;
  }
  // Publish: the temp file is complete and framed, so it can take over as the cache.
  invalidateVerticalMemo();
  Storage.remove((cachePath + rulesCache).c_str());
  if (!Storage.rename((cachePath + rulesCacheTmp).c_str(), (cachePath + rulesCache).c_str())) {
    LOG_ERR("CSS", "Failed to publish rules cache; removing temp");
    Storage.remove((cachePath + rulesCacheTmp).c_str());
    return false;
  }
  LOG_DBG("CSS", "Saved %u rules to cache (incremental)", appendedRuleCount_);
  return true;
}

bool CssParser::loadFromCache(const std::vector<std::string>* usedClasses, const StylesheetFilter* stylesheets) {
  cacheLoadFailedForHeap_ = false;
  if (cachePath.empty()) {
    return false;
  }

  HalFile file;
  if (!Storage.openFileForRead("CSS", cachePath + rulesCache, file)) {
    return false;
  }

  // Clear existing rules
  clear();

  // Read and verify version
  uint8_t version = 0;
  if (file.read(&version, 1) != 1 || version != CssParser::CSS_CACHE_VERSION) {
    LOG_DBG("CSS", "Cache version mismatch (got %u, expected %u), removing stale cache for rebuild", version,
            CssParser::CSS_CACHE_VERSION);
    // Explicitly close() file before calling Storage.remove()
    file.close();
    invalidateVerticalMemo();
    Storage.remove((cachePath + rulesCache).c_str());
    return false;
  }

  // Read rule count
  uint16_t ruleCount = 0;
  if (file.read(&ruleCount, sizeof(ruleCount)) != sizeof(ruleCount)) {
    return false;
  }

  if (ruleCount > MAX_CACHED_RULES) {
    LOG_DBG("CSS", "Invalid cache rule count (%u > %zu)", ruleCount, MAX_CACHED_RULES);
    clear();
    return false;
  }
  StylesheetFilter applied;
  bool heapShort = false;
  if (!readStylesheetTable(file, stylesheets, applied, &heapShort)) {
    clear();
    cacheLoadFailedForHeap_ = heapShort;  // a valid cache; only this load ran short
    return false;
  }

  // A chapter-filtered load keeps only a small subset of a book-wide cache. Reserving the
  // book's full rule count here defeats that filter and can consume the last contiguous block
  // before the first record is even inspected.
  // The cache may hold more rules than the RAM cap allows, so the table is bounded by MAX_RULES
  // on every path (see the loop below). The pools grow on demand and stop at that cap, so there
  // is nothing to reserve up front -- and nothing that can commit a large block before the first
  // record has even been inspected.

  auto hasRemainingBytes = [&file](const size_t neededBytes) -> bool {
    return static_cast<size_t>(file.available()) >= neededBytes;
  };

  // The style payload after the selector is RULE_FIXED_BYTES (file-scope, shared with
  // validateCache). It previously counted the six trailing enum bytes as one, which only
  // ever made this bounds check laxer than the record it guards.

  // Retained rules go through insertOrMerge, whose every allocation is nothrow: a failure to
  // grow returns a result instead of aborting the process the way the old map's internal
  // operator new did under -fno-exceptions. The load stays streamed and chapter-filtered.

  // Read each rule
  for (uint16_t i = 0; i < ruleCount; ++i) {
    // The RAM bound applies to EVERY load, filtered or not: a chapter touching enough classes
    // could otherwise pull more than MAX_RULES out of a cache file that may now hold 4000.
    if (entryCount_ >= MAX_RULES) break;
    uint8_t source = 0;
    // Read selector string
    uint16_t selectorLen = 0;
    if (!hasRemainingBytes(1 + sizeof(selectorLen))) {
      clear();
      return false;
    }
    if (file.read(&source, 1) != 1 || file.read(&selectorLen, sizeof(selectorLen)) != sizeof(selectorLen)) {
      clear();
      return false;
    }
    // A stylesheet this chapter does not link: step over the record without reading it.
    if (!applied.allows(source)) {
      const size_t skip = selectorLen + RULE_FIXED_BYTES;
      if (selectorLen == 0 || selectorLen > MAX_SELECTOR_LENGTH || !hasRemainingBytes(skip) ||
          !file.seekCur(static_cast<int64_t>(skip))) {
        clear();
        return false;
      }
      continue;
    }

    if (selectorLen == 0 || selectorLen > MAX_SELECTOR_LENGTH || !hasRemainingBytes(selectorLen)) {
      LOG_DBG("CSS", "Invalid selector length in cache: %u", selectorLen);
      clear();
      return false;
    }

    // Read into a nothrow-allocated buffer first, not directly into a resized std::string:
    // std::string::resize()'s internal allocator calls bare operator new, which aborts the
    // process on OOM under -fno-exceptions instead of returning an error (see the identical
    // fix applied to FontDecompressor::getBitmap() this session). selectorLen is bounded to
    // MAX_SELECTOR_LENGTH above, so this is only reachable under genuine heap exhaustion
    // (e.g. a large SD-card font's kern/advance tables competing for the same heap) -- in
    // that case we want to fail this cache load gracefully, not crash the whole device.
    auto selectorBuf = makeUniqueNoThrow<char[]>(selectorLen);
    if (!selectorBuf) {
      LOG_ERR("CSS", "OOM allocating %u-byte selector buffer during cache load", selectorLen);
      clear();
      return false;
    }
    if (file.read(reinterpret_cast<uint8_t*>(selectorBuf.get()), selectorLen) != selectorLen) {
      clear();
      return false;
    }
    std::string selector(selectorBuf.get(), selectorLen);

    if (!hasRemainingBytes(RULE_FIXED_BYTES)) {
      LOG_DBG("CSS", "Truncated CSS cache while reading style payload");
      clear();
      return false;
    }

    // Read CssStyle fields
    CssStyle style;
    uint8_t enumVal;

    if (file.read(&enumVal, 1) != 1) {
      clear();
      return false;
    }
    style.textAlign = static_cast<CssTextAlign>(enumVal);

    if (file.read(&enumVal, 1) != 1) {
      clear();
      return false;
    }
    style.fontStyle = static_cast<CssFontStyle>(enumVal);

    if (file.read(&enumVal, 1) != 1) {
      clear();
      return false;
    }
    style.fontWeight = static_cast<CssFontWeight>(enumVal);

    if (file.read(&enumVal, 1) != 1) {
      clear();
      return false;
    }
    style.textDecoration = static_cast<CssTextDecoration>(enumVal & CSS_TEXT_DECORATION_MASK);

    if (file.read(&enumVal, 1) != 1) {
      clear();
      return false;
    }
    style.direction = static_cast<CssTextDirection>(enumVal);

    // Read CssLength fields
    auto readLength = [&file](CssLength& len) -> bool {
      if (file.read(&len.value, sizeof(len.value)) != sizeof(len.value)) {
        return false;
      }
      uint8_t unitVal;
      if (file.read(&unitVal, 1) != 1) {
        return false;
      }
      len.unit = static_cast<CssUnit>(unitVal);
      return true;
    };

    if (!readLength(style.textIndent) || !readLength(style.marginTop) || !readLength(style.marginBottom) ||
        !readLength(style.marginLeft) || !readLength(style.marginRight) || !readLength(style.paddingTop) ||
        !readLength(style.paddingBottom) || !readLength(style.paddingLeft) || !readLength(style.paddingRight) ||
        !readLength(style.imageHeight) || !readLength(style.imageWidth) || !readLength(style.fontSize) ||
        !readLength(style.lineHeight) || !readLength(style.letterSpacing)) {
      clear();
      return false;
    }

    // Read display value
    uint8_t displayVal;
    if (file.read(&displayVal, 1) != 1) {
      clear();
      return false;
    }
    style.display = static_cast<CssDisplay>(displayVal);

    // Read verticalAlign value
    uint8_t verticalAlignVal;
    if (file.read(&verticalAlignVal, 1) != 1) {
      clear();
      return false;
    }
    style.verticalAlign = static_cast<CssVerticalAlign>(verticalAlignVal);

    // Read border edge mask (v9+)
    uint8_t borderVal;
    if (file.read(&borderVal, 1) != 1) {
      clear();
      return false;
    }
    style.borderEdges = borderVal;

    // Read textEmphasis + fontVariant + listStyleType (v11+)
    uint8_t emphasisVal, variantVal, listTypeVal;
    if (file.read(&emphasisVal, 1) != 1 || file.read(&variantVal, 1) != 1 || file.read(&listTypeVal, 1) != 1) {
      clear();
      return false;
    }
    style.textEmphasis = static_cast<CssTextEmphasis>(emphasisVal);
    style.fontVariant = static_cast<CssFontVariant>(variantVal);
    style.listStyleType = static_cast<CssListStyleType>(listTypeVal);

    // Read inkMode (v14+). Anything outside the enum is coerced to Normal: an unrecognised value
    // must never turn into a black panel.
    uint8_t inkModeVal;
    if (file.read(&inkModeVal, 1) != 1) {
      clear();
      return false;
    }
    style.inkMode = inkModeVal == static_cast<uint8_t>(CssInkMode::Inverted) ? CssInkMode::Inverted
                    : inkModeVal == static_cast<uint8_t>(CssInkMode::Shaded) ? CssInkMode::Shaded
                                                                             : CssInkMode::Normal;

    // Read the packed page-break byte (v15+). Bits 6-7 are unused and each 2-bit slot has one
    // undefined value (3), so the byte is masked down to slots the paginator understands rather
    // than trusted: a stray value must degrade to `auto`, never to a spurious forced break.
    uint8_t pageBreaksVal;
    if (file.read(&pageBreaksVal, 1) != 1) {
      clear();
      return false;
    }
    style.pageBreaks = 0;
    for (const CssPageBreakSlot slot : {CssPageBreakSlot::Before, CssPageBreakSlot::After, CssPageBreakSlot::Inside}) {
      const CssPageBreak v = cssPageBreakGet(pageBreaksVal, slot);
      if (v == CssPageBreak::Always || v == CssPageBreak::Avoid) style.setPageBreak(slot, v);
    }

    // Read the packed text-transform/hyphens byte (v18+). Masked down to the bits this build
    // defines: an unknown bit must not survive into a style, and the 2-bit transform slot has no
    // undefined value, so the mask is the whole validation needed.
    uint8_t textFlagsVal;
    if (file.read(&textFlagsVal, 1) != 1) {
      clear();
      return false;
    }
    style.textFlags =
        static_cast<uint8_t>(textFlagsVal & (CSS_TEXT_TRANSFORM_MASK | CSS_HYPHENS_NONE_BIT | CSS_WHITE_SPACE_MASK));

    // Per-side border specs (v26+). A side keeps only its own edge bit, so a corrupt byte cannot
    // draw a line on another edge.
    uint8_t sidesVal[4];
    if (file.read(sidesVal, sizeof(sidesVal)) != sizeof(sidesVal)) {
      clear();
      return false;
    }
    for (size_t side = 0; side < 4; ++side) {
      const uint8_t bit = CssStyle::BORDER_SIDE_BITS[side];
      style.borderSides[side] =
          (sidesVal[side] & bit) ? static_cast<uint8_t>(sidesVal[side] & ~(CssStyle::BORDER_EDGE_MASK & ~bit)) : 0;
    }
    uint8_t familyVal[2];
    if (file.read(familyVal, sizeof(familyVal)) != sizeof(familyVal)) {
      clear();
      return false;
    }
    style.fontFamilyKey = static_cast<uint16_t>(familyVal[0] | familyVal[1] << 8);

    // Read defined flags
    uint32_t definedBits = 0;
    if (file.read(&definedBits, sizeof(definedBits)) != sizeof(definedBits)) {
      clear();
      return false;
    }
    style.defined.textAlign = (definedBits & 1 << 0) != 0;
    style.defined.fontStyle = (definedBits & 1 << 1) != 0;
    style.defined.fontWeight = (definedBits & 1 << 2) != 0;
    style.defined.textDecoration = (definedBits & 1 << 3) != 0;
    style.defined.textIndent = (definedBits & 1 << 4) != 0;
    style.defined.marginTop = (definedBits & 1 << 5) != 0;
    style.defined.marginBottom = (definedBits & 1 << 6) != 0;
    style.defined.marginLeft = (definedBits & 1 << 7) != 0;
    style.defined.marginRight = (definedBits & 1 << 8) != 0;
    style.defined.paddingTop = (definedBits & 1 << 9) != 0;
    style.defined.paddingBottom = (definedBits & 1 << 10) != 0;
    style.defined.paddingLeft = (definedBits & 1 << 11) != 0;
    style.defined.paddingRight = (definedBits & 1 << 12) != 0;
    style.defined.imageHeight = (definedBits & 1 << 13) != 0;
    style.defined.imageWidth = (definedBits & 1 << 14) != 0;
    style.defined.display = (definedBits & 1 << 15) != 0;
    style.defined.direction = (definedBits & 1 << 16) != 0;
    style.defined.verticalAlign = (definedBits & 1 << 17) != 0;
    style.defined.border = (definedBits & 1 << 18) != 0;
    style.defined.textEmphasis = (definedBits & 1 << 19) != 0;
    style.defined.fontVariant = (definedBits & 1 << 20) != 0;
    style.defined.listStyleType = (definedBits & 1 << 21) != 0;
    style.defined.fontSize = (definedBits & 1 << 22) != 0;
    style.defined.inkMode = (definedBits & 1 << 23) != 0;
    style.defined.pageBreak = (definedBits & 1 << 24) != 0;
    style.defined.lineHeight = (definedBits & 1 << 25) != 0;
    style.defined.textTransform = (definedBits & 1 << 26) != 0;
    style.defined.hyphens = (definedBits & 1 << 27) != 0;
    style.defined.letterSpacing = (definedBits & 1 << 28) != 0;
    style.defined.whiteSpace = (definedBits & 1 << 29) != 0;
    style.defined.fontFamily = (definedBits & 1 << 30) != 0;

    // Vertical-scoped rules ("v|...") are consumed exclusively through the streaming
    // collectVerticalStyles() -- loadFromCache feeds the HORIZONTAL layout engine only.
    // Materializing them here grew the resident map by hundreds of EBPAJ rules and pushed the
    // in-session section build over its heap budget (observed: every rebuild aborting with
    // "CSS cache didn't fit in heap").
    if (selector.size() >= 2 && selector[0] == 'v' && selector[1] == '|') continue;

    // Chapter-usage filter: skip class selectors the chapter never references (see header doc).
    // A compound selector names a class on either side and can only match if EVERY one of them
    // is present, so each is checked -- taking the whole tail after the first '.' (as this did
    // before compound keys existed) would test the nonexistent class "callout p" for
    // ".callout p" and drop every descendant rule the chapter needs.
    if (usedClasses != nullptr) {
      std::string_view sel(selector);
      if (sel.size() >= 2 && sel[0] == 'h' && sel[1] == '|') sel.remove_prefix(2);
      // The pseudo-element hangs off the SUBJECT compound with no separator, so it would
      // otherwise be read as part of that compound's class name (".dropcap::first-letter"
      // tests the class "dropcap::first-letter", which no chapter can ever list, and every
      // class-based drop cap rule would be dropped on each cache-loaded open).
      bool selHadPseudo = false;
      sel = CssSelector::withoutFirstLetterPseudo(sel, selHadPseudo);
      bool allClassesUsed = true;
      while (!sel.empty()) {
        const size_t end = sel.find_first_of(" >");
        const std::string_view compound = sel.substr(0, end);
        if (const size_t dot = compound.find('.'); dot != std::string_view::npos) {
          const std::string_view cls = compound.substr(dot + 1);
          bool used = false;
          for (const auto& u : *usedClasses) {
            if (u.size() == cls.size() && strncasecmp(u.c_str(), cls.data(), cls.size()) == 0) {
              used = true;
              break;
            }
          }
          if (!used) {
            allClassesUsed = false;
            break;
          }
        }
        if (end == std::string_view::npos) break;
        sel.remove_prefix(end + 1);
      }
      if (!allClassesUsed) continue;
    }

    // Check only when this rule will allocate. A filtered load may safely stream past hundreds
    // of irrelevant records even when there is not enough heap to materialize the whole cache.
    if (ESP.getMaxAllocHeap() < MIN_MAX_ALLOC_FOR_CSS_RULE) {
      LOG_ERR("CSS", "Low heap (%u bytes) while loading CSS cache at rule %u/%u; aborting cache load",
              ESP.getMaxAllocHeap(), i, ruleCount);
      clear();
      cacheLoadFailedForHeap_ = true;  // cache file is VALID -- caller must not delete/rebuild it
      return false;
    }

    // The incremental (per-file) cache writer can emit the same selector once per CSS file, so
    // replicate the parser's semantics here: later occurrences MERGE onto the earlier entry
    // (applyOver), exactly like a later file's rule block does during a live parse.
    const RuleInsertResult inserted = insertOrMerge(selector, style);
    if (inserted == RuleInsertResult::Limit || inserted == RuleInsertResult::OutOfMemory) {
      LOG_ERR("CSS", "Could not grow CSS rule store at rule %u/%u; aborting cache load", i, ruleCount);
      clear();
      // The cache file itself is VALID -- this is "not right now", so the caller must not
      // delete or rebuild it.
      cacheLoadFailedForHeap_ = true;
      return false;
    }
    noteCombinatorsIn(selector);
  }

  LOG_DBG("CSS", "Loaded %u rules from cache", ruleCount);
  return true;
}
