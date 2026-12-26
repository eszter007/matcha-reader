"""Fake card for test_epub_saved_page.py and test_xtc_saved_page.py, and helpers to build them."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
READER = ROOT / "src/activities/reader"

HAL_STORAGE = r"""
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
struct HalFile {
  std::string data;
  int read(void* out, size_t size) {
    const size_t count = std::min(size, data.size());
    std::memcpy(out, data.data(), count);
    return static_cast<int>(count);
  }
  void close() {}
};
struct FakeStorage {
  std::optional<std::string> file;  // progress.bin
  bool cardFails = false;
  // A card error looks the same as a missing file, as on the device.
  bool exists(const char* path) const {
    const std::string name = path;
    if (name == "/cache") return true;
    return name == "/cache/progress.bin" && file && !cardFails;
  }
  bool mkdir(const char*) const { return true; }
};
inline FakeStorage Storage;
"""

STAGED_FILE = r"""
#pragma once
#include <HalStorage.h>
struct StagedFile {
  static bool openForRead(const char*, const std::string&, HalFile& out) {
    if (!Storage.file || Storage.cardFails) return false;
    out.data = *Storage.file;
    return true;
  }
  static bool save(const char*, const std::string&, const void* data, size_t size) {
    if (Storage.cardFails) return false;
    Storage.file = std::string(static_cast<const char*>(data), size);
    return true;
  }
};
"""

LOGGING = "#pragma once\n#define LOG_ERR(...) ((void)0)\n#define LOG_DBG(...) ((void)0)\n"

EPUB = r"""
#pragma once
#include <string>
struct Epub {
  int textSpine = 0;
  std::string getCachePath() const { return "/cache"; }
  int getSpineItemsCount() const { return 5; }
  int getSpineIndexForTextReference() const { return textSpine; }
};
"""


def function(name, start):
    """The function of src/activities/reader/<name> that begins with `start`."""
    source = (READER / name).read_text()
    at = source.index(start)
    return source[at : source.index("\n}\n", at) + 3]


def part(name, start, end):
    source = (READER / name).read_text()
    at = source.index(start)
    return source[at : source.index(end, at)]


def run(harness):
    with tempfile.TemporaryDirectory(prefix="saved-page-") as directory:
        path = Path(directory)
        for header, text in (("HalStorage.h", HAL_STORAGE), ("StagedFile.h", STAGED_FILE),
                             ("Logging.h", LOGGING), ("Epub.h", EPUB)):
            (path / header).write_text(text)
        (path / "test.cpp").write_text(harness)
        subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wno-unused-variable",
                        "-I", str(path), "-I", str(ROOT / "src"), "-I", str(READER),
                        str(path / "test.cpp"), "-o", str(path / "test")], check=True)
        subprocess.run([str(path / "test")], check=True)
