#pragma once

#include <HalStorage.h>
#include <expat.h>

#include <cstdint>
#include <string>
#include <string_view>

// Reads a chapter's HTML for both layouts: the file, the XML parser, what is left out, and the text offsets.
// ChapterHtmlSlimParser lays the result out as horizontal text, the TextExtractor of VerticalSection as vertical text.
// The offsets are saved in books' positions, so both layouts have to get them from here.
class ChapterHtmlReader {
 public:
  // Tag names are in lower case.
  class Handler {
   public:
    // depth() is the number of elements around the new one, here and in closeElement().
    // False leaves out the text and the elements inside it.
    virtual bool openElement(const char* name, const char** atts) = 0;
    // An element that openElement() is not asked about: one that is never shown (neverShown()), or one inside a
    // part that is left out. Horizontal text keeps no link target inside such a part, vertical text does.
    virtual void passElement(const char* name, const char** atts, bool insideLeftOut) = 0;
    // The end of an element that was opened, or of the outermost one of a part that is left out.
    virtual void closeElement(const char* name, bool leftOut) = 0;
    // `offset` is the text offset of the first character. Text outside <body> is not counted.
    virtual void text(std::string_view text, uint32_t offset, bool counted) = 0;
    // The character that an HTML name such as &nbsp; stands for.
    virtual void entity(std::string_view text, uint32_t offset, bool counted) { this->text(text, offset, counted); }

   protected:
    ~Handler() = default;
  };

  // Error: the HTML is damaged. OutOfMemory and ReadError (the card) say nothing about the HTML: it can parse
  // on the next attempt. Suspended: the slice is over, see limitSlice().
  enum class Status : uint8_t { More, Suspended, Done, Error, OutOfMemory, ReadError };

  ChapterHtmlReader(Handler& handler, const char* logTag) : handler_(handler), logTag_(logTag) {}
  ~ChapterHtmlReader() { close(); }
  ChapterHtmlReader(const ChapterHtmlReader&) = delete;
  ChapterHtmlReader& operator=(const ChapterHtmlReader&) = delete;

  bool open(const std::string& path);
  // Parses the next part of the file, or the rest of the part that was suspended.
  Status step();
  void close();
  // From now on step() ends early, between two elements or texts, at `deadlineMs` or when yieldNow() says so.
  // 0: no limit.
  void limitSlice(uint32_t deadlineMs, bool (*yieldNow)());

  [[nodiscard]] bool isOpen() const { return parser_ != nullptr; }
  [[nodiscard]] bool suspended() const { return suspended_; }
  [[nodiscard]] bool done() const { return done_; }

  [[nodiscard]] int depth() const { return depth_; }
  [[nodiscard]] bool insideBody() const { return insideBody_; }
  // The visible characters read so far: Unicode codepoints of the text in <body>, without what is left out. Text of
  // <rt> is counted.
  [[nodiscard]] uint32_t textOffset() const { return textOffset_; }
  // The same without <rt> text and whitespace, for the reader's character count.
  [[nodiscard]] uint32_t readableChars() const { return readableChars_; }

  [[nodiscard]] uint32_t totalBytes() const { return totalBytes_; }
  // Up to where the file was read, a whole buffer at a time.
  [[nodiscard]] uint32_t bytesRead() { return file_ ? static_cast<uint32_t>(file_.position()) : 0; }
  // Up to where the text was parsed; the whole file after close().
  [[nodiscard]] uint32_t bytesParsed() const;
  // Where <body> starts.
  [[nodiscard]] uint32_t bodyStartByte() const { return bodyStartByte_; }

  // Elements that are not text of the page: <head>, scripts, the brackets around furigana (<rp>) and the page
  // numbers of the printed book. An element with the hidden attribute is the handler's to leave out, as one hidden
  // by CSS is: a hidden <rt> still ends the ruby base before it.
  static bool neverShown(const char* name, const char* const* atts);

 private:
  static void XMLCALL startElement(void* userData, const XML_Char* xmlName, const XML_Char** atts);
  static void XMLCALL endElement(void* userData, const XML_Char* xmlName);
  static void XMLCALL characterData(void* userData, const XML_Char* s, int len);
  static void XMLCALL defaultHandler(void* userData, const XML_Char* s, int len);
  void yieldIfSliceOver();
  // Counts the text. False when it is left out.
  bool countText(std::string_view text, uint32_t& offset, bool& counted);
  Status finishPart(XML_Status status, bool lastPart);
  Status failure() const;

  Handler& handler_;
  const char* const logTag_;
  XML_Parser parser_ = nullptr;
  HalFile file_;
  uint32_t totalBytes_ = 0;
  uint32_t bodyStartByte_ = 0;
  int32_t addedBytes_ = 0;  // what the parser got more than the file has: the DOCTYPE fed in
  bool firstPart_ = true;   // the prolog is inspected once; see XhtmlDoctype.h
  bool done_ = false;
  bool suspended_ = false;
  bool suspendedInLastPart_ = false;

  uint32_t sliceDeadlineMs_ = 0;
  bool (*yieldNow_)() = nullptr;
  uint32_t lastYieldPollMs_ = 0;

  int depth_ = 0;
  int leftOutDepth_ = -1;  // depth() of the element that is left out, -1 outside one
  int rtDepth_ = -1;       // the same for the open <rt>
  bool insideBody_ = false;
  bool rootEnded_ = false;
  uint32_t textOffset_ = 0;
  uint32_t readableChars_ = 0;
};
