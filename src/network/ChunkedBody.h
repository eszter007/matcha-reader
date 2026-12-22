#pragma once

#include <strings.h>

#include <cstdint>
#include <cstring>

// How a request says its body ends. A PUT that says it in a way this server cannot read must be refused
// before the file is touched: WebServer would hand over an empty body.
inline bool isChunkedBody(const char* transferEncoding) { return strcasecmp(transferEncoding, "chunked") == 0; }

// 0 when the body can be read, otherwise the status to refuse it with. A header that was not sent is "".
inline int bodyRefusal(const char* transferEncoding, const char* contentLength) {
  if (!*transferEncoding) return *contentLength ? 0 : 411;
  if (!isChunkedBody(transferEncoding)) return 501;
  return *contentLength ? 400 : 0;  // the two contradict each other
}

// Takes the framing off a request body sent with "Transfer-Encoding: chunked" (RFC 9112, 7.1). Arduino's
// WebServer reads only bodies with a Content-Length.
class ChunkedBody {
 public:
  // Moves the file bytes in `data` to its front and returns how many there are. Bytes after the end of the
  // body are ignored.
  size_t decode(uint8_t* data, const size_t length) {
    size_t out = 0;
    for (size_t pos = 0; pos < length && state < State::Done;) {
      if (state == State::Data) {
        const size_t count = length - pos < left ? length - pos : left;
        memmove(data + out, data + pos, count);
        out += count;
        pos += count;
        left -= count;
        if (left == 0) state = State::DataEnd;
      } else {
        readFraming(data[pos++]);
      }
    }
    return out;
  }

  bool done() const { return state == State::Done; }
  bool failed() const { return state == State::Failed; }

 private:
  enum class State : uint8_t {
    Size,       // hex digits of a chunk size
    Extension,  // the rest of the size line
    Data,
    DataEnd,       // the line end after a chunk
    TrailerStart,  // after the last chunk: an empty line ends the body
    Trailer,
    Done,
    Failed,
  };

  static int hexDigit(const uint8_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    const uint8_t lower = c | 0x20;
    return lower >= 'a' && lower <= 'f' ? lower - 'a' + 10 : -1;
  }

  void readFraming(const uint8_t c) {
    switch (state) {
      case State::Size: {
        const int digit = hexDigit(c);
        if (digit >= 0) {
          if (left > (UINT32_MAX >> 4)) state = State::Failed;
          left = left << 4 | static_cast<uint32_t>(digit);
          hasSize = true;
        } else if (!hasSize || (c != '\r' && c != '\n' && c != ';' && c != ' ' && c != '\t')) {
          state = State::Failed;
        } else {
          state = State::Extension;
          if (c == '\n') endSizeLine();
        }
        break;
      }
      case State::Extension:
        if (c == '\n') endSizeLine();
        break;
      case State::DataEnd:
        if (c == '\n') {
          state = State::Size;
        } else if (c != '\r') {
          state = State::Failed;
        }
        break;
      case State::TrailerStart:
        if (c == '\n') {
          state = State::Done;
        } else if (c != '\r') {
          state = State::Trailer;
        }
        break;
      case State::Trailer:
        if (c == '\n') state = State::TrailerStart;
        break;
      default:
        break;
    }
  }

  void endSizeLine() {
    state = left > 0 ? State::Data : State::TrailerStart;
    hasSize = false;
  }

  uint32_t left = 0;  // bytes of the current chunk still to come, or its size while it is read
  State state = State::Size;
  bool hasSize = false;
};
