"""Run with python3 test/test_persist_read_result.py (requires a host C++ compiler).

Compiles PersistableStoreBase::readDoc() against a fake card and parser: a file that may read later
(low heap, a card error) is Unreadable, one that never will (empty, too large, not JSON) is Damaged.
"""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "lib/Serialization/PersistableStore.cpp").read_text()
start = source.rindex("namespace {", 0, source.index("size_t sizeOf("))
helpers = source[start : source.index("}  // namespace\n", start) + len("}  // namespace\n")]
start = source.index("PersistableStoreBase::ReadResult PersistableStoreBase::readDoc(")
read_doc = source[start : source.index("\n}\n", start) + 3]

harness = r"""
#include <cassert>
#include <cstdint>
#include <map>
#include <string>
#define LOG_INF(...) ((void)0)
#define LOG_ERR(...) ((void)0)
struct String {
  std::string s;
  String(const char* c = "") : s(c) {}
  String(const std::string& t) : s(t) {}
  String& operator+=(const char* c) { s += c; return *this; }
  String operator+(const char* c) const { return String(s + c); }
  const char* c_str() const { return s.c_str(); }
  bool isEmpty() const { return s.empty(); }
  size_t length() const { return s.size(); }
};
struct HalFile {
  size_t bytes = 0;
  size_t size() const { return bytes; }
};
struct FakeCard {
  std::map<std::string, std::string> files;
  bool readFails = false;  // readFile() comes back empty, as on low heap
  bool cutShort = false;   // readFile() returns part of the file, as after a card error
  bool openFails = false;  // the card does not answer
  bool exists(const char* p) const { return files.count(p) > 0; }
  String readFile(const char* p) const {
    std::string name = p;
    if (!exists(p)) name += ".bak";  // as SDCardManager::readFile()
    if (readFails || openFails || !files.count(name)) return String();
    const std::string& t = files.at(name);
    if (t.size() > 50000) return String();  // PersistableStoreBase::READ_FILE_MAX_BYTES
    return String(cutShort ? t.substr(0, t.size() / 2) : t);
  }
  bool openFileForRead(const char*, const char* p, HalFile& f) const {
    if (openFails || !exists(p)) return false;
    f.bytes = files.at(p).size();
    return true;
  }
} Storage;
struct DeserializationError {
  enum Code { Ok, NoMemory, InvalidInput } code = Ok;
  explicit operator bool() const { return code != Ok; }
  bool operator==(Code c) const { return code == c; }
  const char* c_str() const { return ""; }
};
struct JsonDocument {};
bool parserOutOfMemory = false;
DeserializationError deserializeJson(JsonDocument&, const String& json) {
  DeserializationError e;
  if (parserOutOfMemory) e.code = DeserializationError::NoMemory;
  else if (json.s.empty() || json.s.front() != '{' || json.s.back() != '}') e.code = DeserializationError::InvalidInput;
  return e;
}
struct PersistableStoreBase {
  enum class ReadResult : uint8_t { Ok, Missing, Unreadable, Damaged };
  static ReadResult readDoc(const char* path, JsonDocument& doc);
  static constexpr size_t READ_FILE_MAX_BYTES = 50000;
};
""" + helpers + read_doc + r"""
using R = PersistableStoreBase::ReadResult;
R read() {
  JsonDocument doc;
  return PersistableStoreBase::readDoc("/b.json", doc);
}
int main() {
  assert(read() == R::Missing);
  Storage.files["/b.json.tmp"] = "{}";
  assert(read() == R::Ok);  // the copy a stopped save left
  Storage.files["/b.json.tmp"] = "{";
  assert(read() == R::Damaged);
  Storage.files.clear();
  Storage.files["/b.json.bak"] = "{}";
  assert(read() == R::Ok);  // the old file a stopped save kept
  Storage.files["/b.json.bak"] = "{";
  assert(read() == R::Damaged);
  Storage.files["/b.json.bak"] = "";
  assert(read() == R::Damaged);
  Storage.files.clear();

  Storage.files["/b.json"] = "{\"a\":1}";
  assert(read() == R::Ok);
  Storage.readFails = true;
  assert(read() == R::Unreadable);
  Storage.readFails = false;
  parserOutOfMemory = true;
  assert(read() == R::Unreadable);
  parserOutOfMemory = false;
  Storage.cutShort = true;
  assert(read() == R::Unreadable);
  Storage.cutShort = false;
  Storage.openFails = true;
  assert(read() == R::Unreadable);
  Storage.openFails = false;

  Storage.files["/b.json"] = "{\"a\":";
  assert(read() == R::Damaged);
  Storage.files["/b.json"] = "";
  assert(read() == R::Damaged);
  Storage.files["/b.json"] = "{" + std::string(60000, ' ') + "}";
  assert(read() == R::Damaged);
}
"""

with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / "t.cpp"
    exe = Path(tmp) / "t"
    src.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Werror", "-Wno-unused-const-variable", str(src), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("persist read result tests passed")
