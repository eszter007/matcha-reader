#include "ChapterHtmlReader.h"

#include <Arduino.h>
#include <Logging.h>
#include <XmlParserUtils.h>

#include <algorithm>
#include <cstring>

#include "Epub/ParserRules.h"
#include "Epub/VisibleTextUtils.h"
#include "Epub/css/CssSelector.h"
#include "XhtmlDoctype.h"

namespace {

// The time of a card read is mostly latency: four reads of 1 KB take almost four times as long as this one.
constexpr size_t PARSE_BUFFER_SIZE = 4096;

// A tag name in lower case, so <P> is the same tag as <p> in every comparison. KOReader sync also ignores
// case when it counts text and paragraphs. A name too long for the buffer matches no tag and is kept as
// written.
class LowerCaseTagName {
  char buffer[CssElementPath::MAX_TAG_LEN + 1];
  const char* name;

 public:
  explicit LowerCaseTagName(const XML_Char* source) : name(buffer) {
    for (size_t i = 0; i < sizeof(buffer); ++i) {
      const char c = source[i];
      buffer[i] = c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
      if (c == '\0') return;
    }
    name = source;
  }
  LowerCaseTagName(const LowerCaseTagName&) = delete;
  LowerCaseTagName& operator=(const LowerCaseTagName&) = delete;
  const char* get() const { return name; }
};

}  // namespace

bool ChapterHtmlReader::neverShown(const char* name, const char* const* atts) {
  return VisibleTextUtils::isNonVisibleElement(name) || VisibleTextUtils::isPageBreak(atts);
}

bool ChapterHtmlReader::open(const std::string& path) {
  close();
  parser_ = XML_ParserCreate(nullptr);
  if (!parser_) {
    LOG_ERR(logTag_, "OOM: XML parser");
    return false;
  }
  if (!Storage.openFileForRead(logTag_, path, file_)) {
    close();
    return false;
  }
  totalBytes_ = static_cast<uint32_t>(file_.size());
  bodyStartByte_ = 0;
  addedBytes_ = 0;
  firstPart_ = true;
  done_ = suspended_ = suspendedInLastPart_ = false;
  depth_ = 0;
  leftOutDepth_ = rtDepth_ = -1;
  insideBody_ = rootEnded_ = false;
  textOffset_ = readableChars_ = 0;

  XML_SetUserData(parser_, this);
  XML_SetElementHandler(parser_, startElement, endElement);
  XML_SetCharacterDataHandler(parser_, characterData);
  // The Expand form keeps the entities that the DOCTYPE declares working.
  XML_SetDefaultHandlerExpand(parser_, defaultHandler);
  return true;
}

void ChapterHtmlReader::close() {
  destroyXmlParser(parser_);
  if (file_.isOpen()) file_.close();
}

uint32_t ChapterHtmlReader::bytesParsed() const {
  if (!parser_) return totalBytes_;
  const XML_Index at = XML_GetCurrentByteIndex(parser_) - addedBytes_;
  return at <= 0 ? 0 : std::min(static_cast<uint32_t>(at), totalBytes_);
}

void ChapterHtmlReader::limitSlice(const uint32_t deadlineMs, bool (*yieldNow)()) {
  sliceDeadlineMs_ = deadlineMs;
  yieldNow_ = yieldNow;
}

// Called for each element and text. A whole buffer is about half a second of layout, far too long for a menu to wait.
void ChapterHtmlReader::yieldIfSliceOver() {
  if (sliceDeadlineMs_ == 0 || !parser_) return;
  const uint32_t now = millis();
  bool stop = static_cast<int32_t>(now - sliceDeadlineMs_) >= 0;
  if (!stop && yieldNow_ && now - lastYieldPollMs_ >= 2) {
    lastYieldPollMs_ = now;
    stop = yieldNow_();
  }
  if (stop) {
    sliceDeadlineMs_ = 0;  // one stop per slice; expat ignores a second call anyway
    XML_StopParser(parser_, XML_TRUE);
  }
}

// What stopped the parse: low memory, a failed seek (the XML parser has no error then), or the file's text.
ChapterHtmlReader::Status ChapterHtmlReader::failure() const {
  const XML_Error error = XML_GetErrorCode(parser_);
  LOG_ERR(logTag_, "Parse error at line %lu: %s", static_cast<unsigned long>(XML_GetCurrentLineNumber(parser_)),
          XML_ErrorString(error));
  switch (error) {
    case XML_ERROR_NO_MEMORY:
      return Status::OutOfMemory;
    case XML_ERROR_NONE:
      return Status::ReadError;
    default:
      return Status::Error;
  }
}

ChapterHtmlReader::Status ChapterHtmlReader::finishPart(const XML_Status status, const bool lastPart) {
  if (status == XML_STATUS_SUSPENDED) {
    suspended_ = true;
    suspendedInLastPart_ = lastPart;
    return Status::Suspended;
  }
  if (status == XML_STATUS_ERROR) {
    if (!rootEnded_) return failure();
    // Text after the outermost element does not parse. What came before it is shown.
    LOG_INF(logTag_, "Ignoring what follows the outermost element: %s", XML_ErrorString(XML_GetErrorCode(parser_)));
  }
  done_ = lastPart || status == XML_STATUS_ERROR;
  return done_ ? Status::Done : Status::More;
}

ChapterHtmlReader::Status ChapterHtmlReader::step() {
  if (done_) return Status::Done;
  if (suspended_) {
    suspended_ = false;
    return finishPart(XML_ResumeParser(parser_), suspendedInLastPart_);
  }

  void* const buffer = XML_GetBuffer(parser_, PARSE_BUFFER_SIZE);
  if (!buffer) {
    LOG_ERR(logTag_, "OOM: parse buffer");
    return Status::OutOfMemory;
  }
  const int got = file_.read(buffer, PARSE_BUFFER_SIZE);
  if (got < 0 || (got == 0 && file_.available() > 0)) {
    LOG_ERR(logTag_, "File read error");
    return Status::ReadError;
  }
  const bool lastPart = file_.available() == 0;

  if (firstPart_) {
    firstPart_ = false;
    const auto patch = xhtml::findDoctypePatch(static_cast<const char*>(buffer), static_cast<size_t>(got));
    if (patch.inject) {
      // The buffer's tail is dropped with this call; the file resumes after the old DOCTYPE.
      // No slice deadline in here: a suspension in the prolog would leave the DOCTYPE unsent.
      const uint32_t deadline = sliceDeadlineMs_;
      sliceDeadlineMs_ = 0;
      if (XML_ParseBuffer(parser_, static_cast<int>(patch.keep), 0) == XML_STATUS_ERROR ||
          XML_Parse(parser_, xhtml::kExternalDoctype, sizeof(xhtml::kExternalDoctype) - 1, 0) == XML_STATUS_ERROR ||
          !file_.seek(patch.keep + patch.skip)) {
        return failure();
      }
      sliceDeadlineMs_ = deadline;
      addedBytes_ = static_cast<int32_t>(sizeof(xhtml::kExternalDoctype) - 1) - static_cast<int32_t>(patch.skip);
      return Status::More;
    }
  }
  return finishPart(XML_ParseBuffer(parser_, got, lastPart), lastPart);
}

void XMLCALL ChapterHtmlReader::startElement(void* userData, const XML_Char* xmlName, const XML_Char** atts) {
  auto& self = *static_cast<ChapterHtmlReader*>(userData);
  self.yieldIfSliceOver();
  const LowerCaseTagName lowerCaseName(xmlName);
  const char* const name = lowerCaseName.get();
  if (self.leftOutDepth_ >= 0) {
    self.handler_.passElement(name, atts, true);
  } else if (neverShown(name, atts)) {
    self.handler_.passElement(name, atts, false);
    self.leftOutDepth_ = self.depth_;
  } else {
    if (strcmp(name, "body") == 0) {
      self.insideBody_ = true;
      if (self.parser_) self.bodyStartByte_ = self.bytesParsed();
    }
    if (!self.handler_.openElement(name, atts)) {
      self.leftOutDepth_ = self.depth_;
    } else if (self.rtDepth_ < 0 && strcmp(name, "rt") == 0) {
      self.rtDepth_ = self.depth_;
    }
  }
  self.depth_++;
}

void XMLCALL ChapterHtmlReader::endElement(void* userData, const XML_Char* xmlName) {
  auto& self = *static_cast<ChapterHtmlReader*>(userData);
  self.yieldIfSliceOver();
  self.depth_--;
  if (self.depth_ == 0) self.rootEnded_ = true;
  if (self.leftOutDepth_ >= 0 && self.depth_ > self.leftOutDepth_) return;
  const bool leftOut = self.leftOutDepth_ >= 0;
  self.leftOutDepth_ = -1;
  const LowerCaseTagName lowerCaseName(xmlName);
  self.handler_.closeElement(lowerCaseName.get(), leftOut);
  if (self.rtDepth_ == self.depth_) self.rtDepth_ = -1;
  // Text after </body> has no text offset.
  if (strcmp(lowerCaseName.get(), "body") == 0) self.insideBody_ = false;
}

bool ChapterHtmlReader::countText(const std::string_view text, uint32_t& offset, bool& counted) {
  if (leftOutDepth_ >= 0) return false;
  offset = textOffset_;
  counted = insideBody_;
  if (counted) {
    const parser_rules::TextCount count = parser_rules::countText(text.data(), text.size());
    textOffset_ += count.codepoints;
    if (rtDepth_ < 0) readableChars_ += count.readable;
  }
  return true;
}

void XMLCALL ChapterHtmlReader::characterData(void* userData, const XML_Char* s, const int len) {
  auto& self = *static_cast<ChapterHtmlReader*>(userData);
  self.yieldIfSliceOver();
  const std::string_view text(s, static_cast<size_t>(len));
  uint32_t offset;
  bool counted;
  if (self.countText(text, offset, counted)) self.handler_.text(text, offset, counted);
}

void XMLCALL ChapterHtmlReader::defaultHandler(void* userData, const XML_Char* s, const int len) {
  // Anything else expat passes here (comments, the doctype) is not text.
  const std::string_view text = parser_rules::entityText(s, static_cast<size_t>(len));
  if (text.empty()) return;
  auto& self = *static_cast<ChapterHtmlReader*>(userData);
  uint32_t offset;
  bool counted;
  if (self.countText(text, offset, counted)) self.handler_.entity(text, offset, counted);
}
