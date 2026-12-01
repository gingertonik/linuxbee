#!/usr/bin/env python3
"""Builds tests/data/tags/rawfree.m4a: MPEG-4 freeform items marked as text whose bytes are not
text, as iTunes and some converters leave them (fix-m4a-raw; tag-reading.md, R-RAW).

Run from the repository root:   python3 -I tests/data/tags/make_rawfree.py

Needs the Python package mutagen. The fixture is committed; this is kept as the record of exactly
what it holds. It is basic.m4a with four freeform items in Apple's name space, each marked as text
(data type 1):
- Encoding Params: "vers", zero bytes, then bytes that are not UTF-8 (the shape iTunes writes);
- LATIN: Latin-1 bytes that are not UTF-8 ("caf" and the byte E9);
- NULTEXT: ASCII with a zero byte in it ("ab", a zero byte, "cd");
- iTunNORM: real text with a leading space, which stays text and is shown.
"""
from mutagen.mp4 import MP4, MP4FreeForm, AtomDataType
import shutil

SRC = "tests/data/tags/basic.m4a"
OUT = "tests/data/tags/rawfree.m4a"
shutil.copyfile(SRC, OUT)
f = MP4(OUT)
text = AtomDataType.UTF8
f["----:com.apple.iTunes:Encoding Params"] = [MP4FreeForm(
    b"vers\x00\x00\x00\x01acbf\x00\x00\x00\x02brat\x00\x01\xf4\x00cdcv\x00\x01\x05\x81", dataformat=text)]
f["----:com.apple.iTunes:LATIN"] = [MP4FreeForm(b"caf\xe9", dataformat=text)]
f["----:com.apple.iTunes:NULTEXT"] = [MP4FreeForm(b"ab\x00cd", dataformat=text)]
f["----:com.apple.iTunes:iTunNORM"] = [MP4FreeForm(b" 00000A1B 00000B2C", dataformat=text)]
f.save()
print("made", OUT)
