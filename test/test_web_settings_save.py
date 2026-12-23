"""Run with python3 test/test_web_settings_save.py (requires a host C++ compiler).

Compiles CrossPointWebServer::handlePostSettings() against fake stores: the request answers 500 when
SETTINGS or a store behind a dynamic setting could not be saved, and still applies every setting.
"""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/network/CrossPointWebServer.cpp").read_text()
start = source.index("void CrossPointWebServer::handlePostSettings() {")
handler = source[start : source.index("\n}\n", start) + 3]

harness = r"""
#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <type_traits>
#include <vector>
#define LOG_DBG(...) ((void)0)
struct String : std::string {
  String(const char* c = "") : std::string(c) {}
  String(const std::string& s) : std::string(s) {}
  explicit String(size_t n) : std::string(std::to_string(n)) {}
  explicit String(int n) : std::string(std::to_string(n)) {}
};
String operator+(const String& a, const char* b) { return String(static_cast<const std::string&>(a) + b); }
String operator+(const String& a, const String& b) {
  return String(static_cast<const std::string&>(a) + static_cast<const std::string&>(b));
}
// The request body is one "key=value" per line.
struct JsonVariant {
  const std::string* text = nullptr;
  template <typename T>
  bool is() const { return text != nullptr; }
  template <typename T>
  T as() const {
    if constexpr (std::is_same_v<T, int>) return text ? std::stoi(*text) : 0;
    else return text ? *text : T();
  }
};
struct JsonDocument {
  std::map<std::string, std::string> values;
  JsonVariant operator[](const char* key) const {
    const auto it = values.find(key);
    return it == values.end() ? JsonVariant{} : JsonVariant{&it->second};
  }
};
struct DeserializationError {
  explicit operator bool() const { return false; }
  const char* c_str() const { return ""; }
};
DeserializationError deserializeJson(JsonDocument& doc, const String& body) {
  for (size_t at = 0; at < body.size();) {
    const size_t eq = body.find('=', at), end = body.find('\n', at);
    doc.values[body.substr(at, eq - at)] = body.substr(eq + 1, end - eq - 1);
    at = end + 1;
  }
  return {};
}
struct Settings {
  uint8_t toggle = 0;
  char text[8] = "";
  bool saves = true;
  int saveCalls = 0;
  bool saveToFile() { ++saveCalls; return saves; }
} SETTINGS;
enum class SettingType { TOGGLE, ENUM, VALUE, STRING, ACTION };
struct SettingInfo {
  SettingType type;
  const char* key;
  int nameId = 0;
  bool webHidden = false;
  uint8_t Settings::*valuePtr = nullptr;
  std::vector<std::string> enumStringValues;
  std::vector<int> enumValues;
  struct { int min = 0, max = 0; } valueRange;
  size_t stringOffset = 0, stringMaxLen = 0;
  std::function<bool(uint8_t)> valueSetter;
  std::function<bool(const std::string&)> stringSetter;
  const std::vector<int>& enumLabels() const { return enumValues; }
  uint8_t storedFromSlot(uint8_t slot) const { return slot; }
};
bool accountSaves = true;
std::string account;
int serverType = 0;
std::vector<SettingInfo> list;
struct DictionaryEntry {};
struct DictionaryRegistry { static void discover(std::vector<DictionaryEntry>&) {} };
int registryValue = 0;
const std::vector<SettingInfo>& getSettingsList(void*, const std::vector<DictionaryEntry>*) { return list; }
struct { const char* get(int) { return "name"; } } I18N;
constexpr const char* NOT_SAVED = "not saved";
struct Server {
  String body;
  int status = 0;
  bool hasArg(const char*) const { return true; }
  String arg(const char*) const { return body; }
  void send(int code, const char*, const String&) { status = code; }
};
struct CrossPointWebServer {
  enum class ErrorFormat : uint8_t { Json, Text };
  bool readJsonBody(JsonDocument& doc, ErrorFormat) const { return !deserializeJson(doc, server->arg("plain")); }
  Server* server;
  void handlePostSettings();
};
""" + handler.replace("&sdFontSystem.registry()", "&registryValue") + r"""
int post(const char* body) {
  Server server;
  server.body = body;
  CrossPointWebServer web{&server};
  web.handlePostSettings();
  return server.status;
}
int main() {
  SettingInfo toggle{SettingType::TOGGLE, "toggle"};
  toggle.valuePtr = &Settings::toggle;
  SettingInfo user{SettingType::STRING, "koUsername"};
  user.stringSetter = [](const std::string& v) { account = v; return accountSaves; };
  SettingInfo type{SettingType::ENUM, "koServerType"};
  type.enumValues = {0, 1, 2};
  type.valueSetter = [](uint8_t v) { serverType = v; return true; };
  list = {user, type, toggle};

  assert(post("koUsername=a\nkoServerType=1\ntoggle=1\n") == 200);
  assert(account == "a" && serverType == 1 && SETTINGS.toggle == 1 && SETTINGS.saveCalls == 1);

  // The account was not saved: the settings after it are still applied and saved.
  accountSaves = false;
  assert(post("koUsername=b\nkoServerType=2\ntoggle=0\n") == 500);
  assert(account == "b" && serverType == 2 && SETTINGS.toggle == 0 && SETTINGS.saveCalls == 2);
  assert(post("toggle=1\n") == 200);
  accountSaves = true;

  SETTINGS.saves = false;
  assert(post("toggle=1\n") == 500);
}
"""

with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / "t.cpp"
    exe = Path(tmp) / "t"
    src.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", str(src), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("web settings save tests passed")
