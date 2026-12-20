#pragma once

#include <Logging.h>
#include <Memory.h>
#include <Print.h>
#include <WebServer.h>

#include <cstring>
#include <memory>

// Collects a streamed reply into ~1 KB chunks. Each sendContent() is three
// socket writes; hundreds of tiny writes fill lwIP's send queue (errno 11) and
// stall the single-threaded server for seconds while other requests wait.
// A Print, so serializeJson() writes straight into the chunk buffer.
// The buffer is on the heap (1 KB is past the stack budget); without it every write is sent as is.
class ChunkedReply final : public Print {
 public:
  explicit ChunkedReply(WebServer& server) : server_(server), buffer_(makeUniqueNoThrow<char[]>(BUFFER_SIZE)) {
    if (!buffer_) LOG_ERR("WEB", "OOM: %u-byte reply buffer, sending unbuffered", static_cast<unsigned>(BUFFER_SIZE));
  }
  using Print::write;
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t* data, size_t len) override {
    if (used_ + len > BUFFER_SIZE) flush();
    if (!buffer_ || len >= BUFFER_SIZE) {
      server_.sendContent(reinterpret_cast<const char*>(data), len);
      return len;
    }
    memcpy(buffer_.get() + used_, data, len);
    used_ += len;
    return len;
  }
  void flush() override {
    if (used_ == 0) return;
    server_.sendContent(buffer_.get(), used_);
    used_ = 0;
  }
  // Ends the chunked stream after the buffered data.
  void end() {
    flush();
    server_.sendContent("");
  }

 private:
  static constexpr size_t BUFFER_SIZE = 1024;
  WebServer& server_;
  std::unique_ptr<char[]> buffer_;
  size_t used_ = 0;
};
