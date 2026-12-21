"""The built-in vector fonts are whole TrueType files with the coverage the script asks for."""

from pathlib import Path
import re
import struct

root = Path(__file__).resolve().parents[1]
vector = root / "lib/EpdFont/builtinFonts/vector"
script = (root / "lib/EpdFont/scripts/convert-builtin-ttf.py").read_text(encoding="utf-8")
ranges = "".join(re.search(r"UNICODES = \(\s*(.*?)\)", script, re.S)[1].replace('"', "").split())
source = (root / "lib/EpdFont/BuiltinVectorFonts.cpp").read_text(encoding="utf-8")


def font_bytes(header):
    text = header.read_text(encoding="utf-8")
    declared = int(re.search(r"static const uint8_t \w+\[(\d+)\]", text)[1])
    data = bytes(int(b, 16) for b in re.findall(r"0x([0-9A-F]{2})", text.split("= {", 1)[1]))
    assert len(data) == declared, header.name
    assert f"Unicode ranges: {ranges}" in text, f"{header.name} is stale: rerun convert-builtin-ttf.py"
    return data


def tables(data):
    version, count = struct.unpack(">IH", data[:6])
    assert version == 0x00010000, hex(version)
    found = {}
    for i in range(count):
        tag, _, offset, length = struct.unpack(">4sIII", data[12 + 16 * i : 28 + 16 * i])
        assert offset + length <= len(data), tag
        found[tag.decode()] = (offset, length)
    return found


def cmap_codepoints(data, table):
    offset, _ = table
    count = struct.unpack(">H", data[offset + 2 : offset + 4])[0]
    for i in range(count):
        platform, encoding, sub = struct.unpack(">HHI", data[offset + 4 + 8 * i : offset + 12 + 8 * i])
        at = offset + sub
        if struct.unpack(">H", data[at : at + 2])[0] != 4:
            continue
        segs = struct.unpack(">H", data[at + 6 : at + 8])[0] // 2
        ends = struct.unpack(f">{segs}H", data[at + 14 : at + 14 + 2 * segs])
        starts = struct.unpack(f">{segs}H", data[at + 16 + 2 * segs : at + 16 + 4 * segs])
        return {cp for s, e in zip(starts, ends) if s != 0xFFFF for cp in range(s, e + 1)}
    raise AssertionError("no format 4 cmap")


headers = sorted(vector.glob("*_ttf.h"))
assert [h.stem for h in headers] == sorted(
    f"{family}_{style}_ttf" for family in ("notosans", "notoserif") for style in ("regular", "bold", "italic", "bolditalic")
)
for header in headers:
    assert f"builtinFonts/vector/{header.name}" in source, header.name
    data = font_bytes(header)
    found = tables(data)
    for tag in ("cmap", "glyf", "loca", "hmtx", "GSUB", "GPOS"):
        assert tag in found, (header.name, tag)
    assert "fpgm" not in found, f"{header.name}: hinting should be stripped"
    covered = cmap_codepoints(data, found["cmap"])
    for text in ("Nguyễn Trãi ổn định", "Zażółć gęślą jaźń", "€ − ² ﬁ"):
        missing = [c for c in text if c != " " and ord(c) not in covered]
        assert not missing, (header.name, missing)
    assert 0x0410 not in covered, f"{header.name}: Cyrillic is not in the subset"
print(f"{len(headers)} built-in vector fonts checked")
