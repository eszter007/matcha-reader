#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

// Where the current chapter opens once it is loaded: one target at a time, so a new one replaces the old.
//
// Page      a page number, or the place the reader was at when the chapter was dropped. That place
//           also has the chapter's page total and the text position, which find it again when the
//           pages are laid out differently.
// LastPage  the chapter's last page (a backward turn into it).
// Link      a footnote or contents target inside the chapter.
// Text      an exact text position from a sync, resolved even when the page numbers still match.
// Fraction  a part of the chapter, 0..1 (Go to %).
class PlaceToOpen {
 public:
  enum class Target : uint8_t { Page, LastPage, Link, Text, Fraction };
  // What buildTarget() answers for LastPage, whose number is unknown until the chapter is laid out.
  static constexpr int LAST_PAGE = UINT16_MAX;
  static constexpr uint32_t CHAPTER_END = UINT32_MAX;

  static PlaceToOpen atPage(const int page) {
    PlaceToOpen place;
    place.page_ = page;
    return place;
  }
  static PlaceToOpen atLastPage() {
    PlaceToOpen place;
    place.target_ = Target::LastPage;
    return place;
  }
  // An empty anchor is the chapter's first page.
  static PlaceToOpen atLink(std::string anchor) {
    PlaceToOpen place;
    if (anchor.empty()) return place;
    place.target_ = Target::Link;
    place.link_ = std::move(anchor);
    return place;
  }
  static PlaceToOpen atFraction(const float fraction) {
    PlaceToOpen place;
    place.target_ = Target::Fraction;
    place.fraction_ = std::clamp(fraction, 0.0f, 1.0f);
    return place;
  }
  // `page` and `total` are used where the text position cannot be resolved.
  static PlaceToOpen atText(const uint32_t text, const int page, const int total) {
    PlaceToOpen place = saved(page, total, text);
    place.target_ = Target::Text;
    return place;
  }
  static PlaceToOpen saved(const int page, const int total, const std::optional<uint32_t> text) {
    PlaceToOpen place;
    place.remember(page, total, text);
    return place;
  }

  // The place on screen, before its chapter is dropped. A target the chapter has not reached yet stays
  // in force, except an exact text position, which the one on screen replaces.
  //
  // `text` is where the page starts and `nextText` where the one after it does: CHAPTER_END for the
  // last page, empty when unknown. A text looked for earlier that is still on the page is kept, so
  // repeated layout changes do not move the place back to a page start each time.
  void remember(const int page, const int total, std::optional<uint32_t> text,
                const std::optional<uint32_t> nextText = std::nullopt) {
    if (target_ == Target::Text) target_ = Target::Page;
    if (text && lastText_ && nextText && *lastText_ >= *text && *lastText_ < *nextText) text = lastText_;
    page_ = page;
    total_ = total;
    text_ = text;
    lastText_ = text;
  }
  // The reader is on `page` of the layout that will show it, so nothing has to be rescaled. keepText
  // for a page that only stands in for the one holding the text.
  void settleOn(const int page, const bool keepText = false) {
    page_ = page;
    total_ = 0;
    if (!keepText) forgetText();
  }
  // As settleOn(), with the total and the text position still to be applied.
  void setPage(const int page) { page_ = page; }
  // Forgets the total and the text position: the reader moved on, or the place has been found. A link,
  // fraction or last-page target stays.
  void forgetLayout() {
    total_ = 0;
    forgetText();
  }
  // The chapter is on the target's page. The total and text position stay for a chapter whose page
  // count is not final yet.
  void targetReached() {
    if (target_ == Target::Text) forgetLayout();
    target_ = Target::Page;
    link_.clear();
  }

  bool is(const Target target) const { return target_ == target; }
  int page() const { return page_; }
  // The chapter's page count where the place was saved, 0 when unknown.
  int total() const { return total_; }
  const std::optional<uint32_t>& text() const { return text_; }
  const std::string& link() const { return link_; }
  bool hasLayout() const { return total_ > 0 || text_.has_value(); }
  // The text position decides the page; no other target outranks it.
  bool followsText() const { return text_.has_value() && (is(Target::Page) || is(Target::Text)); }
  // The page a build lays out first; LAST_PAGE is past every chapter's end.
  int buildTarget() const { return is(Target::LastPage) ? LAST_PAGE : std::max(0, page_); }

  // The page to show in a chapter laid out to pageCount pages. textPage is the page holding text(), if
  // it was found. A Link is looked up by the caller; this is its page when the chapter lacks it.
  int pageIn(const int pageCount, const std::optional<int> textPage) const {
    if (is(Target::LastPage)) return clampPage(LAST_PAGE, pageCount);
    if (is(Target::Fraction)) return pageAtFraction(pageCount);
    return rescaled(page_, pageCount, textPage);
  }
  int pageAtFraction(const int pageCount) const {
    return clampPage(static_cast<int>(fraction_ * static_cast<float>(pageCount)), pageCount);
  }
  // Where `page` is after a new layout. textPage follows the text, though an image-only page shares its
  // position with neighbouring text and may resolve beside it. Without it, the page is scaled by how
  // the page count changed: a guess that lands up to a page away.
  int rescaled(const int page, const int pageCount, const std::optional<int> textPage) const {
    if (textPage.has_value()) return clampPage(*textPage, pageCount);
    if (total_ <= 0 || pageCount == total_) return clampPage(page, pageCount);
    return clampPage(
        static_cast<int>(static_cast<float>(page) / static_cast<float>(total_) * static_cast<float>(pageCount)),
        pageCount);
  }

 private:
  static int clampPage(const int page, const int pageCount) {
    return pageCount <= 0 ? 0 : std::clamp(page, 0, pageCount - 1);
  }
  void forgetText() {
    text_.reset();
    if (target_ == Target::Text) target_ = Target::Page;
  }

  Target target_ = Target::Page;
  int page_ = 0;
  int total_ = 0;
  std::optional<uint32_t> text_;
  std::optional<uint32_t> lastText_;  // the last text_, kept after the place was found
  float fraction_ = 0.0f;
  std::string link_;
};
