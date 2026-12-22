"""Run with python3 test/test_bookmark_message.py.

The EPUB reader shows the bookmark message only after addBookmark() did something: with no page to mark,
the message of an earlier toggle must not come back. Every toggle asks addBookmark() whether it did, so a
failed save can say so.
"""

from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
source = "".join(
    (ROOT / "src/activities/reader" / name).read_text()
    for name in ("EpubReaderActivity.cpp", "EpubReaderActivityToolbar.cpp")
)

calls = source.count("bookmarks_.showMessage()")
guarded = len(re.findall(r"if\s*\(\s*addBookmark\(\)(?:\s*&&\s*bookmarks_\.changeFailed\(\))?\s*\)\s*\{?\s*bookmarks_\.showMessage\(\)", source))
assert calls > 0, "no bookmark message found"
assert guarded == calls, f"{calls - guarded} bookmark messages shown without asking addBookmark()"
toggles = len(re.findall(r"(?<!::)\baddBookmark\(\)(?!\s*\{)", source))
asked = len(re.findall(r"if\s*\(\s*addBookmark\(\)", source))
assert toggles > 0, "no bookmark toggle found"
assert asked == toggles, f"{toggles - asked} bookmark toggles ignore what addBookmark() returned"
# Toggle Bookmark in the list menu says what changed, as the user guide says.
menu = source[source.index("case EpubReaderMenuActivity::MenuAction::TOGGLE_BOOKMARK:") :]
menu = menu[: menu.index("break;")]
assert re.search(r"if\s*\(\s*addBookmark\(\)\s*\)\s*bookmarks_\.showMessage\(\)", menu), "Toggle Bookmark shows no message"
print("bookmark message tests passed")
