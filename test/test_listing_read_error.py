"""Run with python3 test/test_listing_read_error.py (requires a host C++ compiler).

Compiles HalFile::openNextFile() against a stand-in for SdFat: a card read error has an
answer of its own, a handle that cannot be allocated marks the listing as failed, and the end of the
folder does neither.
"""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "lib/hal/HalStorage.cpp").read_text()
start = source.index("HalFile HalFile::openNextFile()")
methods = source[start : source.index("bool HalFile::isOpen()", start)]

harness = r"""
#include <cassert>
#include <memory>
#include <new>
#include <utility>
#define LOG_ERR(...) ((void)0)
// As SdFat 2.3.1: no entry at the end and on an error, which only the folder's error bits tell apart.
struct FsFile {
  bool open = false;
  int entries = 0;
  int errorAt = -1;
  unsigned char error = 0;
  bool isOpen() const { return open; }
  unsigned char getError() const { return open ? error : 0xFF; }
  FsFile openNextFile() {
    if (!open) return {};
    if (errorAt == 0) {
      error |= 2;
      return {};
    }
    errorAt--;
    if (entries == 0) return {};
    entries--;
    return {true};
  }
};
struct HalStorage {
  struct StorageLock {
    StorageLock() {}
    ~StorageLock() {}
  };
};
bool noMemory = false;
struct HalFile {
  struct Impl {
    explicit Impl(FsFile f) : file(f) {}
    static void* operator new(size_t size, const std::nothrow_t&) noexcept {
      return noMemory ? nullptr : ::operator new(size);
    }
    static void operator delete(void* p) { ::operator delete(p); }
    FsFile file;
    bool listingFailed = false;
    bool listingReadError = false;
  };
  HalFile() = default;
  explicit HalFile(std::unique_ptr<Impl> i) : impl(std::move(i)) {}
  HalFile openNextFile();
  bool listingFailed() const;
  bool listingReadError() const;
  explicit operator bool() const { return impl && impl->file.isOpen(); }
  std::unique_ptr<Impl> impl;
};
""" + methods + r"""
HalFile folder(int entries, int errorAt, bool open = true) {
  return HalFile(std::unique_ptr<HalFile::Impl>(new (std::nothrow) HalFile::Impl({open, entries, errorAt})));
}
int list(HalFile& dir) {
  int n = 0;
  while (dir.openNextFile()) n++;
  return n;
}

int main() {
  for (const int entries : {0, 3}) {
    HalFile dir = folder(entries, -1);
    assert(list(dir) == entries && !dir.listingFailed() && !dir.listingReadError());
    assert(!dir.openNextFile() && !dir.listingFailed() && !dir.listingReadError());  // asked again after the end
  }
  for (const int errorAt : {0, 1, 3}) {
    HalFile dir = folder(3, errorAt);
    assert(list(dir) == errorAt && dir.listingReadError() && !dir.listingFailed());
  }
  HalFile closed = folder(0, -1, false);
  assert(!closed.openNextFile() && !closed.listingFailed() && !closed.listingReadError());
  HalFile dir = folder(3, -1);
  noMemory = true;
  assert(!dir.openNextFile() && dir.listingFailed() && !dir.listingReadError());
}
"""

with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "listing.cpp"
    executable = Path(directory) / "listing"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Listing read error checks passed")
