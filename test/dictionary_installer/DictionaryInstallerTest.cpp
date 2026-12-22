#include <HalStorage.h>
#include <gtest/gtest.h>
#include <util/DictionaryInstaller.h>

#include <fstream>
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
// vocab.idx.new in (4), vocab.dat.new in (5).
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

INSTANTIATE_TEST_SUITE_P(EachRename, SwapFailureTest, ::testing::Values(1, 2, 3, 4, 5));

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

// Whatever change of the card a power loss cuts off, the next start ends with one complete
// version: the old files, with their marker if they had one, or the new ones with theirs.
TEST_F(DictionaryInstallerTest, PowerLossDuringTheSwapLeavesOneVersion) {
  for (const bool fromPack : {true, false}) {
    bool finished = false;
    int losses = 0;
    for (int at = 1; !finished; at++) {
      SCOPED_TRACE(::testing::Message() << "change " << at << (fromPack ? " with" : " without") << " a marker");
      std::filesystem::remove_all(card("dictionaries"));
      put("dictionaries/jp/vocab.idx", "OLD-IDX");
      put("dictionaries/jp/vocab.dat", "OLD-DAT");
      put("dictionaries/jp/mydict.dat", "mine");
      if (fromPack) put("dictionaries/jp/.matcha-dict", "jp 2.0\n");
      put("dictionaries/.pack.zip", jpZip());
      fakesd::reset(dir.path());
      fakesd::powerLossAt = at;
      try {
        finished = dictinstall::installFromZip("/dictionaries/.pack.zip", jpPack(), nullptr, nullptr, nullptr) ==
                   dictinstall::Result::Ok;
        ASSERT_TRUE(finished);
      } catch (const fakesd::PowerLoss&) {
        losses++;
      }
      fakesd::reset(dir.path());
      dictinstall::recoverInterrupted("jp");

      dictinstall::Marker marker;
      const bool hasMarker = dictinstall::readMarker("jp", marker);
      const bool isNew = hasMarker && std::string(marker.version) == "2.1";
      EXPECT_EQ(hasMarker, fromPack || isNew);
      EXPECT_EQ(get("dictionaries/jp/vocab.idx"), isNew ? "NEW-IDX" : "OLD-IDX");
      EXPECT_EQ(get("dictionaries/jp/vocab.dat"), isNew ? std::string(10000, 'd') : "OLD-DAT");
      EXPECT_EQ(get("dictionaries/jp/mydict.dat"), "mine");
      for (const char* left : {"vocab.idx.matcha-old", "vocab.dat.matcha-old", ".matcha-dict.matcha-old"}) {
        EXPECT_FALSE(has(std::string("dictionaries/jp/") + left)) << left;
      }
      EXPECT_FALSE(dictinstall::recoverInterrupted("jp"));
    }
    EXPECT_GE(losses, fromPack ? 8 : 6);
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
