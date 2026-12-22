#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Installs a dictionary pack downloaded from the dictionaries release: one zip whose
// dictionaries/<folder>/<file> entries replace those files in dictLanguageDir(<folder>).
// Files of the folder that the pack does not hold (a user's own dictionaries) are left alone.
namespace dictinstall {

// Written next to a pack's files after a complete install: "<id> <version>". A folder without
// it holds dictionaries the user copied in, which the reader never offers to update.
constexpr const char* MARKER_NAME = ".matcha-dict";
constexpr size_t MAX_ID_LEN = 23;
constexpr size_t MAX_NAME_LEN = 47;  // a longer manifest name is dropped
constexpr size_t MAX_VERSION_LEN = 23;
constexpr size_t MAX_PACK_FILES = 16;

// The folders a pack may install into, in the order of the Dictionary Settings rows.
// tools/dict_convert/make_dict_manifest.py keeps the same list.
constexpr const char* FOLDERS[] = {"jp", "zh", "yue"};

struct Marker {
  char id[MAX_ID_LEN + 1] = {};
  char version[MAX_VERSION_LEN + 1] = {};
};

// One installable pack from the manifest.
struct Pack {
  std::string id;       // "jp", "zh-hans", "zh-hant", "yue"
  std::string folder;   // "jp", "zh" or "yue"
  std::string version;  // compared for equality only
  std::string url;
  std::string name;       // what the pack holds, e.g. "Jitendex + JMnedict"; may be empty
  uint32_t size = 0;      // zip size in bytes
  uint32_t unpacked = 0;  // bytes the pack's files take once installed
};

enum class Result : uint8_t { Ok, Cancelled, BadArchive, Corrupt, WriteFailed };

// The dictionaries folder downloads go to: /.dictionaries when the card has one, else
// /dictionaries, created when missing. Empty on failure.
std::string ensureRootDir();

// Parses dictionaries.json. Packs with a folder other than jp, zh or yue, or with a field
// missing, are skipped. False when the document is not a manifest this firmware reads.
bool parseManifest(const char* json, size_t length, std::vector<Pack>& out);

// The marker of dictLanguageDir(<folder>), false when there is none.
bool readMarker(const char* folder, Marker& out);

// Finishes or undoes a swap that a power loss cut short, so that the folder holds files of one
// version. Files the user copied over it since are kept. Changes nothing when the leftovers do not
// tell what happened, or when the card cannot be read. True when it changed something.
bool recoverInterrupted(const char* folder);

// Bytes done so far and in total; called between chunks.
using ProgressFn = void (*)(void* ctx, uint64_t done, uint64_t total);

// Unpacks the pack at zipPath into dictLanguageDir(<folder>). Every file is written to
// "<name>.new" and checked against the zip's CRC before any installed file is touched, so a
// failure or a cancel leaves the installed dictionary as it was; the .new files are removed.
// The swap sets the old files aside and puts them back if it cannot finish.
Result installFromZip(const char* zipPath, const Pack& pack, ProgressFn progress, void* ctx, const bool* cancel);

}  // namespace dictinstall
