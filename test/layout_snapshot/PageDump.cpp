// The standard and stub headers come first, so the macros below open up only the Epub headers. Some
// fields of PageBox, PageHorizontalRule and ImageBlock have no accessor.
#include <EpdFontFamily.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Utf8.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#define class struct
#define private public
#include <Epub/Page.h>
#undef private
#undef class

#include <BidiUtils.h>

#include "PageDump.h"

namespace {

__attribute__((format(printf, 2, 3))) void add(std::string& out, const char* format, ...) {
  char buffer[FOOTNOTE_HREF_LEN + 128];
  va_list args;
  va_start(args, format);
  vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  out += buffer;
}

std::string fontName(const int font) {
  switch (font) {
    case 0:
      return "reader";
    case NOTOSERIF_12_FONT_ID:
      return "serif12";
    case NOTOSERIF_14_FONT_ID:
      return "serif14";
    case NOTOSERIF_16_FONT_ID:
      return "serif16";
    case NOTOSERIF_18_FONT_ID:
      return "serif18";
    default:
      return "font" + std::to_string(font);
  }
}

const char* alignmentName(const CssTextAlign alignment) {
  switch (alignment) {
    case CssTextAlign::Justify:
      return "justify";
    case CssTextAlign::Left:
      return "left";
    case CssTextAlign::Center:
      return "center";
    case CssTextAlign::Right:
      return "right";
    case CssTextAlign::None:
      break;
  }
  return "none";
}

// The part of the style the section cache keeps; the rest has already become positions.
std::string styleRow(const BlockStyle& style) {
  std::string out = "  style ";
  out += fontName(style.fontId);
  add(out, " %s%s", alignmentName(style.alignment), style.textAlignDefined ? "" : "?");
  if (style.isRtl) out += " rtl";
  if (style.directionDefined) out += " dir-set";
  if (style.marginTop || style.marginRight || style.marginBottom || style.marginLeft) {
    add(out, " margin=%d,%d,%d,%d", style.marginTop, style.marginRight, style.marginBottom, style.marginLeft);
  }
  if (style.paddingTop || style.paddingRight || style.paddingBottom || style.paddingLeft) {
    add(out, " padding=%d,%d,%d,%d", style.paddingTop, style.paddingRight, style.paddingBottom, style.paddingLeft);
  }
  if (style.textIndentDefined) add(out, " indent=%d", style.textIndent);
  if (style.letterSpacing) add(out, " letter-spacing=%d", style.letterSpacing);
  if (style.characterSpacing) add(out, " character-spacing=%d", style.characterSpacing);
  if (style.inkModeDefined) add(out, " ink=%d", static_cast<int>(style.inkMode));
  return out + "\n";
}

std::string wordFlags(const uint8_t style) {
  std::string out;
  if (style & EpdFontFamily::BOLD) out += 'b';
  if (style & EpdFontFamily::ITALIC) out += 'i';
  if (style & EpdFontFamily::UNDERLINE) out += 'u';
  if (style & EpdFontFamily::STRIKETHROUGH) out += 's';
  if (EpdFontFamily::isSmallCaps(style)) {
    out += 'c';
  } else {
    if (style & EpdFontFamily::SUP) out += '^';
    if (style & EpdFontFamily::SUB) out += '_';
  }
  if (style & EpdFontFamily::RUBY_CONTINUE) out += 'r';
  return out;
}

std::string wordEntry(const TextBlock& block, const uint16_t i) {
  std::string out;
  if (block.wordStartsParagraph(i)) out += "¶";
  add(out, "%d:", block.wordXpos(i));
  out += visibleText(block.wordText(i));
  const auto range = block.wordSourceRange(i);
  add(out, "@%u+%u", range.start, range.end - range.start);
  const std::string flags = wordFlags(block.wordStyle(i));
  if (!flags.empty()) out += "/" + flags;
  if (block.wordHasDiscretionaryHyphen(i)) out += "/hyphen";
  if (block.wordFontSlot(i) != 0) {
    out += "/" + fontName(block.wordFont(i));
    if (block.wordFontScale(i) != TextBlock::WORD_SCALE_ONE) add(out, "*%u", block.wordFontScale(i));
  }
  if (block.focusBoundary(i) != 0) add(out, "/focus%u>%u", block.focusBoundary(i), block.focusSplitX(i));
  if (i < block.getRubyTexts().size() && !block.getRubyTexts()[i].empty()) {
    out += "{" + visibleText(block.getRubyTexts()[i].c_str()) + "}";
  }
  if (block.displayForm(i) != nullptr) out += "=" + visibleText(block.displayForm(i));
  return out;
}

std::string lineRows(const PageLine& line) {
  const TextBlock& block = *line.getBlock();
  std::string out;
  add(out, "  line %d,%d", line.xPos, line.yPos);
  if (const auto& cap = block.getDropCap(); cap.present()) {
    add(out, " drop-cap U+%04X prefix U+%04X at %d,%d scale=%u face=%u", cap.cp, cap.prefixCp, cap.inkLeft, cap.inkTop,
        cap.scale, cap.style);
  }
  out += "\n";
  // A right-to-left word gets a row of its own, or a viewer mixes up the order of a shared row.
  bool rtl = false;
  for (uint16_t i = 0; i < block.wordCount(); ++i) rtl = rtl || BidiUtils::startsWithRtl(block.wordText(i));
  for (uint16_t i = 0; i < block.wordCount(); ++i) {
    out += i == 0 || rtl ? "    " : "  ";
    out += wordEntry(block, i);
    if (rtl || i + 1 == block.wordCount()) out += "\n";
  }
  return out;
}

std::string imageRow(const PageImage& image, const std::string& folder) {
  const ImageBlock& block = image.getImageBlock();
  std::string out;
  add(out, "  image %d,%d %dx%d", image.xPos, image.yPos, block.width, block.height);
  if (block.rotated) add(out, " rotated reserve=%d", block.reserveMargin_);
  const auto name = [&folder](const std::string& path) {
    const size_t at = path.find(folder);
    return at == std::string::npos ? path : path.substr(at + folder.size());
  };
  return out + " " + name(block.imagePath) + " from " + name(block.srcPath) + "\n";
}

std::string boxRow(const PageBox& box) {
  std::string out;
  add(out, "  box %d,%d %dx%d", box.xPos, box.yPos, box.width, box.height);
  static constexpr const char* SIDES[] = {"top", "right", "bottom", "left"};
  for (size_t i = 0; i < 4; ++i) {
    if (box.sides[i] == 0) continue;
    add(out, " %s=%u/%d", SIDES[i], CssStyle::lineWidthOf(box.sides[i]),
        static_cast<int>(CssStyle::lineStyleOf(box.sides[i])));
  }
  if (box.fill != PageBox::FILL_NONE) add(out, " fill=%u", box.fill);
  return out + "\n";
}

}  // namespace

std::string visibleText(const char* text) {
  std::string out;
  const auto* p = reinterpret_cast<const unsigned char*>(text);
  while (*p != '\0') {
    const auto* start = p;
    const uint32_t cp = utf8NextCodepoint(&p);
    if (cp == ' ') {
      out += "␣";
    } else if (cp < 0x20 || cp == 0xA0 || cp == 0xAD || cp == 0x3000 || (cp >= 0x2000 && cp <= 0x200F) ||
               utf8IsInvisibleFormat(cp)) {
      add(out, "<%04X>", cp);
    } else {
      out.append(reinterpret_cast<const char*>(start), p - start);
    }
  }
  return out;
}

std::string dumpPage(const Page& page, const std::string& folder) {
  std::string out;
  std::string style;
  for (const auto& element : page.elements) {
    switch (element->getTag()) {
      case TAG_PageLine: {
        const auto& line = static_cast<const PageLine&>(*element);
        // Named once, until a line has another one.
        if (std::string row = styleRow(line.getBlock()->getBlockStyle()); row != style) {
          out += row;
          style = std::move(row);
        }
        out += lineRows(line);
        break;
      }
      case TAG_PageImage:
        out += imageRow(static_cast<const PageImage&>(*element), folder);
        break;
      case TAG_PageHorizontalRule: {
        const auto& rule = static_cast<const PageHorizontalRule&>(*element);
        add(out, "  rule %d,%d %ux%u\n", rule.xPos, rule.yPos, rule.width, rule.thickness);
        break;
      }
      case TAG_PageBox:
        out += boxRow(static_cast<const PageBox&>(*element));
        break;
    }
  }
  for (const auto& link : page.links) {
    add(out, "  link %d,%d %dx%d %s%s\n", link.x, link.y, link.width, link.height, link.href, link.note ? " note" : "");
  }
  for (const auto& note : page.footnotes) add(out, "  note \"%s\" %s\n", note.number, note.href.c_str());
  return out;
}
