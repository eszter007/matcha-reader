"""Run with python3 test/test_read_file_limit.py.

PersistableStoreBase::READ_FILE_MAX_BYTES must match the size above which SDCardManager::readFile() returns
nothing. The SDK keeps that limit inside readFile(), so the two are compared here.
"""

from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
sdk = (ROOT / "freeink-sdk/libs/hardware/SDCardManager/src/SDCardManager.cpp").read_text()
ours = (ROOT / "lib/Serialization/PersistableStore.h").read_text()

body = sdk[sdk.index("String SDCardManager::readFile(") :]
body = body[: body.index("\n}\n")]
sdk_limit = re.search(r"constexpr size_t maxSize = (\d+);", body)
our_limit = re.search(r"static constexpr size_t READ_FILE_MAX_BYTES = (\d+);", ours)
assert sdk_limit, "SDCardManager::readFile() limit not found"
assert our_limit, "READ_FILE_MAX_BYTES not found"
assert sdk_limit.group(1) == our_limit.group(1), (
    f"READ_FILE_MAX_BYTES is {our_limit.group(1)}, SDCardManager::readFile() limit is {sdk_limit.group(1)}"
)
print("read file limit tests passed")
