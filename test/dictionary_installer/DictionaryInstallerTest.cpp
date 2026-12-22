#include <HalStorage.h>
#include <gtest/gtest.h>
#include <util/BookDictionary.h>
#include <util/DictionaryInstaller.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "test/ScopedTempDir.h"

namespace {

// Bitwise CRC-32, independent of the installer's table version.
uint32_t referenceCrc(const std::string& data) {
  uint32_t crc = 0xFFFFFFFF;
  for (const unsigned char c : data) {
    crc ^= c;
    for (int bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ (0xEDB88320 & (0u - (crc & 1)));
  }
  return ~crc;
}

void le16(std::string& out, uint16_t v) {
  out.push_back(static_cast<char>(v));
  out.push_back(static_cast<char>(v >> 8));
}
void le32(std::string& out, uint32_t v) {
  le16(out, static_cast<uint16_t>(v));
  le16(out, static_cast<uint16_t>(v >> 16));
}

// A stored (uncompressed) zip. `badCrcFor` writes a wrong CRC for that entry.
std::string buildZip(const std::vector<std::pair<std::string, std::string>>& entries,
                     const std::string& badCrcFor = "") {
  std::string out;
  std::string central;
  for (const auto& [name, data] : entries) {
    const uint32_t crc = name == badCrcFor ? referenceCrc(data) ^ 1 : referenceCrc(data);
    const uint32_t offset = static_cast<uint32_t>(out.size());
    le32(out, 0x04034b50);
    le16(out, 20);
    le16(out, 0);
    le16(out, 0);  // stored
    le32(out, 0);
    le32(out, crc);
    le32(out, static_cast<uint32_t>(data.size()));
    le32(out, static_cast<uint32_t>(data.size()));
    le16(out, static_cast<uint16_t>(name.size()));
    le16(out, 0);
    out += name;
    out += data;

    le32(central, 0x02014b50);
    le16(central, 20);
    le16(central, 20);
    le16(central, 0);
    le16(central, 0);
    le32(central, 0);
    le32(central, crc);
    le32(central, static_cast<uint32_t>(data.size()));
    le32(central, static_cast<uint32_t>(data.size()));
    le16(central, static_cast<uint16_t>(name.size()));
    le16(central, 0);
    le16(central, 0);
    le16(central, 0);
    le16(central, 0);
    le32(central, 0);
    le32(central, offset);
    central += name;
  }
  const uint32_t centralOffset = static_cast<uint32_t>(out.size());
  out += central;
  le32(out, 0x06054b50);
  le16(out, 0);
  le16(out, 0);
  le16(out, static_cast<uint16_t>(entries.size()));
  le16(out, static_cast<uint16_t>(entries.size()));
  le32(out, static_cast<uint32_t>(central.size()));
  le32(out, centralOffset);
  le16(out, 0);
  return out;
}

class DictionaryInstallerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fakesd::reset(dir.path());
    std::filesystem::create_directories(dir.path() / "dictionaries");
  }

  std::filesystem::path card(const std::string& path) const { return dir.path() / path; }
  void put(const std::string& path, const std::string& data) {
    std::filesystem::create_directories(card(path).parent_path());
    std::ofstream(card(path), std::ios::binary) << data;
  }
  std::string get(const std::string& path) const {
    std::ifstream in(card(path), std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
  }
  bool has(const std::string& path) const { return std::filesystem::exists(card(path)); }

  dictinstall::Pack jpPack() const {
    dictinstall::Pack pack;
    pack.id = "jp";
    pack.folder = "jp";
    pack.version = "2.1";
    return pack;
  }
  std::string jpZip(const std::string& badCrcFor = "") const {
    return buildZip({{"README.txt", "read me"},
                     {"dictionaries/", ""},
                     {"dictionaries/jp/", ""},
                     {"dictionaries/jp/vocab.idx", "NEW-IDX"},
                     {"dictionaries/jp/vocab.dat", std::string(10000, 'd')}},
                    badCrcFor);
  }

  ScopedTempDir dir;
};

TEST_F(DictionaryInstallerTest, ParsesManifestAndSkipsBadEntries) {
  const std::string json = R"({"version":1,"dictionaries":[
    {"id":"jp","folder":"jp","version":"2.1","url":"http://x/jp.zip","size":100,"unpacked":400,"name":"Jitendex + JMnedict"},
    {"id":"zh-hans","folder":"zh","version":"2.0","url":"http://x/s.zip","size":50,"unpacked":50,
     "name":"a name far too long to show on one row of the pack list"},
    {"id":"nosize","folder":"yue","version":"1","url":"http://x/n.zip","size":50},
    {"id":"evil","folder":"../etc","version":"1","url":"http://x/e.zip","size":1},
    {"id":"ko","folder":"ko","version":"1","url":"http://x/k.zip","size":1},
    {"id":"nourl","folder":"yue","version":"1","size":1}]})";
  std::vector<dictinstall::Pack> packs;
  ASSERT_TRUE(dictinstall::parseManifest(json.data(), json.size(), packs));
  ASSERT_EQ(packs.size(), 2u);
  EXPECT_EQ(packs[0].id, "jp");
  EXPECT_EQ(packs[0].size, 100u);
  EXPECT_EQ(packs[0].unpacked, 400u);
  EXPECT_EQ(packs[0].name, "Jitendex + JMnedict");
  EXPECT_EQ(packs[1].folder, "zh");
  EXPECT_TRUE(packs[1].name.empty());  // over MAX_NAME_LEN: dropped, the pack itself kept
}

TEST_F(DictionaryInstallerTest, RejectsOtherManifestVersions) {
  const std::string json = R"({"version":2,"dictionaries":[]})";
  std::vector<dictinstall::Pack> packs;
  EXPECT_FALSE(dictinstall::parseManifest(json.data(), json.size(), packs));
  EXPECT_FALSE(dictinstall::parseManifest("not json", 8, packs));
}

TEST_F(DictionaryInstallerTest, FreshInstallWritesFilesAndMarker) {
  put("dictionaries/.pack.zip", jpZip());
  uint64_t lastDone = 0, lastTotal = 0;
  auto progress = [](void* ctx, uint64_t done, uint64_t total) {
    auto* values = static_cast<std::pair<uint64_t*, uint64_t*>*>(ctx);
    *values->first = done;
    *values->second = total;
  };
  std::pair<uint64_t*, uint64_t*> ctx{&lastDone, &lastTotal};
  EXPECT_EQ(dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), progress, &ctx, nullptr),
            dictinstall::Result::Ok);
  EXPECT_EQ(get("dictionaries/jp/vocab.idx"), "NEW-IDX");
  EXPECT_EQ(get("dictionaries/jp/vocab.dat"), std::string(10000, 'd'));
  EXPECT_FALSE(has("dictionaries/jp/vocab.idx.new"));
  EXPECT_FALSE(has("dictionaries/README.txt"));
  EXPECT_FALSE(has("README.txt"));
  EXPECT_EQ(lastDone, lastTotal);
  EXPECT_EQ(lastTotal, 10007u);

  dictinstall::Marker marker;
  ASSERT_TRUE(dictinstall::readMarker("jp", marker));
  EXPECT_STREQ(marker.id, "jp");
  EXPECT_STREQ(marker.version, "2.1");
}

TEST_F(DictionaryInstallerTest, UpdateKeepsTheUsersOtherFiles) {
  put("dictionaries/jp/vocab.idx", "OLD-IDX");
  put("dictionaries/jp/mydict.dat", "mine");
  put("dictionaries/jp/extra/kept.txt", "mine too");
  put("dictionaries/.pack.zip", jpZip());
  EXPECT_EQ(dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), nullptr, nullptr, nullptr),
            dictinstall::Result::Ok);
  EXPECT_EQ(get("dictionaries/jp/vocab.idx"), "NEW-IDX");
  EXPECT_EQ(get("dictionaries/jp/mydict.dat"), "mine");
  EXPECT_EQ(get("dictionaries/jp/extra/kept.txt"), "mine too");
}

TEST_F(DictionaryInstallerTest, CorruptPackLeavesInstalledFilesAlone) {
  put("dictionaries/jp/vocab.idx", "OLD-IDX");
  put("dictionaries/jp/vocab.dat", "OLD-DAT");
  put("dictionaries/jp/.matcha-dict", "jp 2.0\n");
  put("dictionaries/.pack.zip", jpZip("dictionaries/jp/vocab.dat"));
  EXPECT_EQ(dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), nullptr, nullptr, nullptr),
            dictinstall::Result::Corrupt);
  EXPECT_EQ(get("dictionaries/jp/vocab.idx"), "OLD-IDX");
  EXPECT_EQ(get("dictionaries/jp/vocab.dat"), "OLD-DAT");
  EXPECT_FALSE(has("dictionaries/jp/vocab.idx.new"));
  EXPECT_FALSE(has("dictionaries/jp/vocab.dat.new"));
  dictinstall::Marker marker;
  ASSERT_TRUE(dictinstall::readMarker("jp", marker));
  EXPECT_STREQ(marker.version, "2.0");
}

TEST_F(DictionaryInstallerTest, TruncatedDownloadIsRejected) {
  put("dictionaries/jp/vocab.idx", "OLD-IDX");
  const std::string zip = jpZip();
  put("dictionaries/.pack.zip", zip.substr(0, zip.size() / 2));
  EXPECT_EQ(dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), nullptr, nullptr, nullptr),
            dictinstall::Result::BadArchive);
  EXPECT_EQ(get("dictionaries/jp/vocab.idx"), "OLD-IDX");
}

TEST_F(DictionaryInstallerTest, CancelDuringUnpackLeavesInstalledFilesAlone) {
  put("dictionaries/jp/vocab.idx", "OLD-IDX");
  put("dictionaries/.pack.zip", jpZip());
  const bool cancel = true;
  EXPECT_EQ(dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), nullptr, nullptr, &cancel),
            dictinstall::Result::Cancelled);
  EXPECT_EQ(get("dictionaries/jp/vocab.idx"), "OLD-IDX");
  EXPECT_FALSE(has("dictionaries/jp/vocab.idx.new"));
}

TEST_F(DictionaryInstallerTest, FullCardDuringUnpackLeavesInstalledFilesAlone) {
  put("dictionaries/jp/vocab.idx", "OLD-IDX");
  put("dictionaries/.pack.zip", jpZip());
  fakesd::failWriteAt = 2;
  EXPECT_EQ(dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), nullptr, nullptr, nullptr),
            dictinstall::Result::WriteFailed);
  EXPECT_EQ(get("dictionaries/jp/vocab.idx"), "OLD-IDX");
  EXPECT_FALSE(has("dictionaries/jp/vocab.idx.new"));
  EXPECT_FALSE(has("dictionaries/jp/vocab.dat.new"));
}

// Renames during the swap: marker aside (1), vocab.idx aside (2), vocab.dat aside (3),
// vocab.idx.new in (4), vocab.dat.new in (5), marker in (6).
class SwapFailureTest : public DictionaryInstallerTest, public ::testing::WithParamInterface<int> {};

TEST_P(SwapFailureTest, PutsTheOldDictionaryBack) {
  put("dictionaries/jp/vocab.idx", "OLD-IDX");
  put("dictionaries/jp/vocab.dat", "OLD-DAT");
  put("dictionaries/jp/.matcha-dict", "jp 2.0\n");
  put("dictionaries/.pack.zip", jpZip());
  fakesd::failRenameAt = GetParam();
  EXPECT_EQ(dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), nullptr, nullptr, nullptr),
            dictinstall::Result::WriteFailed);
  EXPECT_EQ(get("dictionaries/jp/vocab.idx"), "OLD-IDX");
  EXPECT_EQ(get("dictionaries/jp/vocab.dat"), "OLD-DAT");
  for (const char* left :
       {"vocab.idx.new", "vocab.dat.new", "vocab.idx.matcha-old", "vocab.dat.matcha-old", ".matcha-dict.matcha-old"}) {
    EXPECT_FALSE(has(std::string("dictionaries/jp/") + left)) << left;
  }
  dictinstall::Marker marker;
  ASSERT_TRUE(dictinstall::readMarker("jp", marker));
  EXPECT_STREQ(marker.version, "2.0");
}

INSTANTIATE_TEST_SUITE_P(EachRename, SwapFailureTest, ::testing::Values(1, 2, 3, 4, 5, 6));

TEST_F(DictionaryInstallerTest, SuccessfulUpdateLeavesNoOldCopies) {
  put("dictionaries/jp/vocab.idx", "OLD-IDX");
  put("dictionaries/jp/.matcha-dict", "jp 2.0\n");
  put("dictionaries/.pack.zip", jpZip());
  EXPECT_EQ(dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), nullptr, nullptr, nullptr),
            dictinstall::Result::Ok);
  EXPECT_FALSE(has("dictionaries/jp/vocab.idx.matcha-old"));
  EXPECT_FALSE(has("dictionaries/jp/.matcha-dict.matcha-old"));
  dictinstall::Marker marker;
  ASSERT_TRUE(dictinstall::readMarker("jp", marker));
  EXPECT_STREQ(marker.version, "2.1");
}

using Files = std::map<std::string, std::string>;

// A card folder before an install, and how a cut-off install of vocab.dat, .idx and .title leaves it.
class InterruptedInstallTest : public DictionaryInstallerTest {
 protected:
  static Files version(const std::string& name) {
    return {{"vocab.dat", name + "-DAT"}, {"vocab.idx", name + "-IDX"}, {"vocab.title", name + "-TITLE"}};
  }
  static std::vector<Files> layouts() {
    Files pack = version("OLD");
    pack[".matcha-dict"] = "jp 2.0\n";
    Files noTitle = pack;
    noTitle.erase("vocab.title");
    return {pack, version("OLD"), noTitle, {{"jmdict.dat", "OLD-DAT"}, {"jmdict.idx", "OLD-IDX"}}, {}};
  }
  void copy(const Files& files) {
    for (const auto& [name, data] : files) put("dictionaries/jp/" + name, data);
  }
  Files folder() const {
    Files out;
    for (const auto& entry : std::filesystem::directory_iterator(card("dictionaries/jp"))) {
      const std::string name = entry.path().filename().string();
      out[name] = get("dictionaries/jp/" + name);
    }
    return out;
  }
  // The files a reader uses: no leftovers, no markers.
  Files dictionary() const {
    Files out = folder();
    std::erase_if(out, [](const auto& f) { return !f.first.starts_with("vocab.") || leftover(f.first); });
    return out;
  }
  // An unpacked file whose installed file was never set aside.
  bool waiting() const {
    const Files files = folder();
    return std::any_of(files.begin(), files.end(), [&files](const auto& f) {
      if (!f.first.ends_with(".new") || f.first == ".matcha-dict.new") return false;
      return files.count(f.first.substr(0, f.first.size() - 4) + ".matcha-old") == 0;
    });
  }
  static bool leftover(const std::string& name) { return name.ends_with(".new") || name.ends_with(".matcha-old"); }
  // Installs over `before` and loses power at change `at`. False when the install got to its end.
  bool cutInstall(const Files& before, const int at) {
    std::filesystem::remove_all(card("dictionaries"));
    std::filesystem::create_directories(card("dictionaries/jp"));
    copy(before);
    std::vector<std::pair<std::string, std::string>> entries;
    for (const auto& [name, data] : version("NEW")) entries.emplace_back("dictionaries/jp/" + name, data);
    put("dictionaries/.pack.zip", buildZip(entries));
    fakesd::reset(dir.path());
    fakesd::powerLossAt = at;
    bool cut = false;
    try {
      EXPECT_EQ(dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), nullptr, nullptr, nullptr),
                dictinstall::Result::Ok);
    } catch (const fakesd::PowerLoss&) {
      cut = true;
    }
    fakesd::reset(dir.path());
    return cut;
  }
  // Recovers, with a second power loss at change `at` of the recovery (0: none).
  void recover(const int at = 0) {
    fakesd::powerLossAt = at;
    try {
      dictinstall::recoverInterrupted("jp");
    } catch (const fakesd::PowerLoss&) {
    }
    fakesd::reset(dir.path());
    dictinstall::recoverInterrupted("jp");
  }
  // Index and data of one version, or neither.
  static bool usable(const Files& files) {
    const auto idx = files.find("vocab.idx"), dat = files.find("vocab.dat");
    if (idx == files.end() || dat == files.end()) return idx == files.end() && dat == files.end();
    return idx->second.substr(0, 3) == dat->second.substr(0, 3);
  }
};

// Whatever change of the card a power loss cuts off, also one in the recovery: the folder ends with
// the old files and their marker, or the new ones with theirs, or in one case without.
TEST_F(InterruptedInstallTest, EveryCutLeavesOneVersion) {
  const auto before = layouts();
  for (size_t layout = 0; layout < before.size(); layout++) {
    for (int at = 1; cutInstall(before[layout], at); at++) {
      for (int again = 0; again < 14; again++) {
        SCOPED_TRACE(::testing::Message() << "layout " << layout << " change " << at << " again " << again);
        ASSERT_TRUE(cutInstall(before[layout], at));
        recover(again);
        dictinstall::Marker marker;
        const bool isNew = dictinstall::readMarker("jp", marker) && std::string(marker.version) == "2.1";
        Files left = folder();
        // Unpacked files nothing uses may wait for the next install.
        std::erase_if(left, [](const auto& f) { return f.first.ends_with(".new"); });
        Files expected = before[layout];
        if (isNew) {
          for (const auto& [name, data] : version("NEW")) expected[name] = data;
          expected[".matcha-dict"] = "jp 2.1\n";
        } else if (left.count("vocab.idx") && left["vocab.idx"] == "NEW-IDX" && !before[layout].count("vocab.title")) {
          // Every file with an old version is replaced and only the new title is missing. A copy made
          // by hand looks the same, so it stays as it is.
          EXPECT_EQ(dictionary(), (Files{{"vocab.dat", "NEW-DAT"}, {"vocab.idx", "NEW-IDX"}}));
          continue;
        }
        EXPECT_EQ(left, expected);
      }
    }
  }
}

// The user copies a dictionary by hand after the power loss: a zip has no marker.
TEST_F(InterruptedInstallTest, ADictionaryCopiedSinceIsKept) {
  const auto before = layouts();
  for (size_t layout = 0; layout < before.size(); layout++) {
    for (int at = 1; cutInstall(before[layout], at); at++) {
      SCOPED_TRACE(::testing::Message() << "layout " << layout << " change " << at);
      copy(version("USR"));
      dictinstall::recoverInterrupted("jp");
      EXPECT_EQ(dictionary(), version("USR"));
      // Only unpacked files may wait, for the next install.
      for (const auto& [name, data] : folder()) EXPECT_FALSE(name.ends_with(".matcha-old") && !waiting()) << name;
    }
  }
}

// Only some files copied since: the recovery changes nothing the reader uses, or leaves one version.
// Unless the reader has a whole version then, no unpacked or old file is gone.
TEST_F(InterruptedInstallTest, APartlyCopiedSetIsNeverMixed) {
  const auto layoutsBefore = layouts();
  const char* const names[] = {"vocab.dat", "vocab.idx", "vocab.title"};
  for (size_t layout = 0; layout < layoutsBefore.size(); layout++) {
    for (int at = 1; cutInstall(layoutsBefore[layout], at); at++) {
      for (int subset = 1; subset < 7; subset++) {
        SCOPED_TRACE(::testing::Message() << "layout " << layout << " change " << at << " subset " << subset);
        Files installed = layoutsBefore[layout];
        installed.erase(".matcha-dict");
        ASSERT_TRUE(cutInstall(layoutsBefore[layout], at));
        for (int k = 0; k < 3; k++) {
          if (subset >> k & 1) copy({{names[k], version("USR")[names[k]]}});
        }
        const Files was = dictionary();
        const Files before = folder();
        const bool untouchedFile = waiting();
        dictinstall::recoverInterrupted("jp");
        const Files now = dictionary();
        if (now != was) EXPECT_TRUE(usable(now));
        const Files after = folder();
        const auto holds = [&after](const std::string& data) {
          return std::any_of(after.begin(), after.end(), [&data](const auto& f) { return f.second == data; });
        };
        const bool whole = now == version("NEW") || (now.count("vocab.idx") && now == installed);
        if (untouchedFile && !whole) {
          for (const auto& [name, data] : before) {
            if (leftover(name) && !name.starts_with(".matcha-dict")) EXPECT_TRUE(holds(data)) << name;
          }
        }
      }
    }
  }
}

// Cut after vocab.dat was set aside, then only vocab.dat copied by hand: every file has its place, but
// of two versions. The unpacked and the old files can still repair it.
TEST_F(InterruptedInstallTest, AHalfCopyKeepsItsRepairFiles) {
  const Files cut = {{"vocab.dat", "USR-DAT"},     {"vocab.dat.matcha-old", "OLD-DAT"},
                     {"vocab.dat.new", "NEW-DAT"}, {"vocab.idx", "OLD-IDX"},
                     {"vocab.idx.new", "NEW-IDX"}, {".matcha-dict.new", "jp 2.1\n"},
                     {"vocab.title", "OLD-TITLE"}, {"vocab.title.new", "NEW-TITLE"}};
  std::filesystem::create_directories(card("dictionaries/jp"));
  copy(cut);
  EXPECT_FALSE(dictinstall::recoverInterrupted("jp"));
  EXPECT_EQ(folder(), cut);
}

// A listing that a card error ends early shows too few leftovers: nothing is concluded from it.
TEST_F(InterruptedInstallTest, AListingCutShortChangesNothing) {
  const auto before = layouts();
  for (int at = 1; cutInstall(before[0], at); at++) {
    const Files left = folder();
    for (int entries = 0; entries < static_cast<int>(left.size()); entries++) {
      SCOPED_TRACE(::testing::Message() << "change " << at << " entries " << entries);
      fakesd::listErrorAfter = entries;
      EXPECT_FALSE(dictinstall::recoverInterrupted("jp"));
      EXPECT_EQ(folder(), left);
    }
  }
}

// The card refuses every rename, or one of them again while the old files go back.
TEST_F(InterruptedInstallTest, ARollbackThatFailsIsFinishedAtTheNextOpen) {
  Files old = version("OLD");
  old[".matcha-dict"] = "jp 2.0\n";
  for (int first = 1; first <= 8; first++) {
    for (int again = 0; again <= 7; again++) {
      SCOPED_TRACE(::testing::Message() << "rename " << first << " again " << again);
      std::filesystem::remove_all(card("dictionaries"));
      copy(old);
      std::vector<std::pair<std::string, std::string>> entries;
      for (const auto& [name, data] : version("NEW")) entries.emplace_back("dictionaries/jp/" + name, data);
      put("dictionaries/.pack.zip", buildZip(entries));
      fakesd::reset(dir.path());
      fakesd::failRenameAt = first;
      fakesd::failRenameAgainAt = again == 0 ? 0 : first + again;
      if (again == 0) fakesd::failRenamesFrom = first;
      EXPECT_EQ(dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), nullptr, nullptr, nullptr),
                dictinstall::Result::WriteFailed);
      fakesd::reset(dir.path());
      dictinstall::recoverInterrupted("jp");
      const Files now = dictionary();
      EXPECT_TRUE(now == version("OLD") || now == version("NEW"));
      dictinstall::Marker marker;
      ASSERT_TRUE(dictinstall::readMarker("jp", marker));
      EXPECT_STREQ(marker.version, now == version("OLD") ? "2.0" : "2.1");
    }
  }
}

// Leftovers of older firmware, which wrote the marker last and staged none.
TEST_F(InterruptedInstallTest, LeftoversWithoutAStagedMarkerEndUsable) {
  const auto before = layouts();
  for (size_t layout = 0; layout < before.size(); layout++) {
    for (int at = 1; cutInstall(before[layout], at); at++) {
      SCOPED_TRACE(::testing::Message() << "layout " << layout << " change " << at);
      std::filesystem::remove(card("dictionaries/jp/.matcha-dict.new"));
      dictinstall::recoverInterrupted("jp");
      EXPECT_TRUE(usable(dictionary()));
      if (before[layout].count("vocab.idx")) EXPECT_TRUE(has("dictionaries/jp/vocab.idx"));
    }
  }
}

// A marker the card does not give is no proof of anything; an empty or cut one means not finished.
TEST_F(InterruptedInstallTest, AnUnreadableMarkerChangesNothing) {
  Files finished = version("NEW");
  finished["vocab.dat.matcha-old"] = "OLD-DAT";
  finished["vocab.idx.matcha-old"] = "OLD-IDX";
  finished.erase("vocab.idx");
  for (const char* marker : {"jp 2.1\n", "", "jp"}) {
    SCOPED_TRACE(marker);
    std::filesystem::remove_all(card("dictionaries/jp"));
    finished[".matcha-dict"] = marker;
    copy(finished);
    fakesd::unreadable = "/dictionaries/jp/.matcha-dict";
    EXPECT_FALSE(dictinstall::recoverInterrupted("jp"));
    EXPECT_EQ(folder(), finished);
    fakesd::unreadable.clear();
    EXPECT_TRUE(dictinstall::recoverInterrupted("jp"));
    const bool valid = std::string(marker) == "jp 2.1\n";
    EXPECT_EQ(get("dictionaries/jp/vocab.dat"), valid ? "NEW-DAT" : "OLD-DAT");
    EXPECT_FALSE(has("dictionaries/jp/vocab.idx.matcha-old"));
  }
}

TEST_F(DictionaryInstallerTest, ReinstallAfterAPowerLossLeavesNoOldCopies) {
  put("dictionaries/jp/vocab.idx", "OLD-IDX");
  put("dictionaries/jp/vocab.dat", "OLD-DAT");
  put("dictionaries/.pack.zip", jpZip());
  fakesd::powerLossAt = 2;
  EXPECT_THROW(dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), nullptr, nullptr, nullptr),
               fakesd::PowerLoss);
  fakesd::reset(dir.path());
  EXPECT_EQ(dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), nullptr, nullptr, nullptr),
            dictinstall::Result::Ok);
  EXPECT_EQ(get("dictionaries/jp/vocab.idx"), "NEW-IDX");
  EXPECT_FALSE(has("dictionaries/jp/vocab.idx.matcha-old"));
  EXPECT_FALSE(has("dictionaries/jp/vocab.dat.matcha-old"));
}

// A Cantonese book reads the Mandarin dictionary when its own is missing.
TEST_F(DictionaryInstallerTest, OpeningABookRecoversTheDictionaryItFallsBackTo) {
  for (const char* cut : {"yue", "zh", "jp"}) {
    std::filesystem::remove_all(card("dictionaries"));
    const std::string folder = std::string("dictionaries/") + cut + "/";
    put(folder + "vocab.idx.matcha-old", "OLD-IDX");
    put(folder + "vocab.dat.matcha-old", "OLD-DAT");
    DictIndex::releases = 0;
    selectBookDictionary(std::string(cut) == "jp" ? "jp" : "yue", /*recover=*/true);
    EXPECT_EQ(DictIndex::selected, cut);
    EXPECT_EQ(DictIndex::releases, 1);
  }
  std::filesystem::remove_all(card("dictionaries"));
  put("dictionaries/jp/vocab.idx.matcha-old", "OLD-IDX");
  selectBookDictionary("jp", /*recover=*/false);
  EXPECT_FALSE(has("dictionaries/jp/vocab.idx"));
}

TEST_F(DictionaryInstallerTest, RejectsPathsOutsideTheFolder) {
  put("dictionaries/.pack.zip", buildZip({{"dictionaries/jp/vocab.idx", "x"}, {"dictionaries/jp/../../evil", "x"}}));
  EXPECT_EQ(dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), nullptr, nullptr, nullptr),
            dictinstall::Result::BadArchive);
  EXPECT_FALSE(has("dictionaries/jp/vocab.idx"));
  EXPECT_FALSE(has("evil"));
}

TEST_F(DictionaryInstallerTest, RejectsAPackForAnotherFolder) {
  put("dictionaries/.pack.zip", buildZip({{"dictionaries/zh/vocab.idx", "x"}}));
  EXPECT_EQ(dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), nullptr, nullptr, nullptr),
            dictinstall::Result::BadArchive);
}

TEST_F(DictionaryInstallerTest, UserFolderWithoutMarkerHasNoMarker) {
  put("dictionaries/jp/vocab.idx", "mine");
  dictinstall::Marker marker;
  EXPECT_FALSE(dictinstall::readMarker("jp", marker));
  put("dictionaries/jp/.matcha-dict", "garbage");
  EXPECT_FALSE(dictinstall::readMarker("jp", marker));
}

}  // namespace
