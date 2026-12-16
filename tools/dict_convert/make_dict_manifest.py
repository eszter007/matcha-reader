#!/usr/bin/env python3
"""Writes dictionaries.json, the list the reader's dictionary installer downloads.

Each pack is given as ID=VERSION=ZIP, or ID=VERSION=ZIP=BASE_URL for a pack uploaded to another
release than --base-url, for example:

  make_dict_manifest.py --base-url https://github.com/eszter007/matcha-reader-assets/releases/download/dictionaries-2.0 \\
      jp=2.0=japanese-dictionaries.zip zh-hans=2.0=dictionaries-zh-simplified.zip \\
      zh-hant=2.0=dictionaries-zh-traditional.zip yue=2.0=dictionaries-yue.zip \\
      --name "jp=Jitendex + JMnedict" --name "zh-hans=CC-CEDICT" \\
      --name "zh-hant=CC-CEDICT + MoE" --name "yue=CC-Canto + CC-CEDICT" > dictionaries.json

--name sets the title the reader shows for a pack (what it contains); without it the reader shows
the language.

The pack's folder (jp, zh or yue) is read from the zip. To update one language, upload its new
zip to a new release and run this again with that pack's new version and BASE_URL, the others
unchanged. Upload the result to the dictionaries-manifest release.
"""

import argparse
import json
import os
import sys
import zipfile

FOLDERS = ("jp", "zh", "yue")  # dictinstall::FOLDERS in src/util/DictionaryInstaller.h
MANIFEST_VERSION = 1
MAX_NAME_LEN = 47  # dictinstall::MAX_NAME_LEN


def pack_entry(spec, base_url):
    parts = spec.split("=", 3)
    if len(parts) < 3:
        sys.exit(f"expected ID=VERSION=ZIP[=BASE_URL], got {spec!r}")
    pack_id, version, path = parts[:3]
    base_url = parts[3] if len(parts) == 4 else base_url
    if not pack_id or " " in pack_id or len(pack_id) > 23 or not version or " " in version or len(version) > 23:
        sys.exit(f"bad id or version in {spec!r}")
    with zipfile.ZipFile(path) as archive:
        folders = set()
        unpacked = 0
        for info in archive.infolist():
            parts = info.filename.split("/")
            if len(parts) == 3 and parts[0] == "dictionaries" and parts[2]:
                folders.add(parts[1])
                unpacked += info.file_size
        if archive.testzip() is not None:
            sys.exit(f"{path}: damaged zip")
    if len(folders) != 1 or next(iter(folders)) not in FOLDERS:
        sys.exit(f"{path}: expected files under exactly one of dictionaries/{{{','.join(FOLDERS)}}}/, found {sorted(folders)}")
    return {
        "id": pack_id,
        "folder": folders.pop(),
        "version": version,
        "url": base_url.rstrip("/") + "/" + os.path.basename(path),
        "size": os.path.getsize(path),
        "unpacked": unpacked,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--base-url", required=True, help="release download URL the zips are uploaded to")
    parser.add_argument("--name", action="append", default=[], metavar="ID=TEXT", help="title shown for a pack")
    parser.add_argument("packs", nargs="+", metavar="ID=VERSION=ZIP[=BASE_URL]")
    args = parser.parse_args()
    entries = [pack_entry(spec, args.base_url) for spec in args.packs]
    names = {}
    for item in args.name:
        pack_id, sep, name = item.partition("=")
        if not sep:
            sys.exit(f"expected --name ID=TEXT, got {item!r}")
        if pack_id in names:
            sys.exit(f"--name given twice for {pack_id!r}")
        names[pack_id] = name
    for pack_id, name in names.items():
        if pack_id not in {entry["id"] for entry in entries}:
            sys.exit(f"--name for unknown pack {pack_id!r}")
        if not name or len(name.encode()) > MAX_NAME_LEN:
            sys.exit(f"--name for {pack_id!r} must be 1..{MAX_NAME_LEN} bytes")
    for entry in entries:
        if entry["id"] in names:
            entry["name"] = names[entry["id"]]
    ids = [entry["id"] for entry in entries]
    if len(set(ids)) != len(ids):
        sys.exit("duplicate pack id")
    json.dump({"version": MANIFEST_VERSION, "dictionaries": entries}, sys.stdout, indent=1)
    sys.stdout.write("\n")


if __name__ == "__main__":
    main()
