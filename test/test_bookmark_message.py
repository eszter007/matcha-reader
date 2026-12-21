"""Run with python3 test/test_bookmark_message.py.

The EPUB reader shows the bookmark message only after addBookmark() did something: with no page to mark,
the message of an earlier toggle must not come back.
"""

from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()

calls = source.count("bookmarks_.showMessage()")
guarded = len(re.findall(r"if\s*\(\s*addBookmark\(\)\s*\)\s*\{?\s*bookmarks_\.showMessage\(\)", source))
assert calls > 0, "no bookmark message found"
assert guarded == calls, f"{calls - guarded} bookmark messages shown without asking addBookmark()"
print("bookmark message tests passed")
