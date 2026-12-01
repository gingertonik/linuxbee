#!/usr/bin/env python3
"""Builds tests/data/tags/rawfree_names.m4a: two MPEG-4 freeform items marked as text whose bytes
are not text, under names a change can reach (W-RAW, the exact name; fix-m4a-raw, the review's
needs-planner 1 and 2).

Run from the repository root:   python3 -I tests/data/tags/make_rawfree_names.py

Needs the Python package mutagen. The fixture is committed; this is kept as the record of exactly
what it holds. It is basic.m4a with two freeform items in Apple's name space, each marked as text
(data type 1) and holding Latin-1 bytes that are not UTF-8:
- LATIN: "caf" and the byte E9 (an other key's name);
- LABEL: "Hidd", the byte E9 and "n" (the name the Publisher field is written under).
"""
from mutagen.mp4 import MP4, MP4FreeForm, AtomDataType
import shutil

SRC = "tests/data/tags/basic.m4a"
OUT = "tests/data/tags/rawfree_names.m4a"
shutil.copyfile(SRC, OUT)
f = MP4(OUT)
text = AtomDataType.UTF8
f["----:com.apple.iTunes:LATIN"] = [MP4FreeForm(b"caf\xe9", dataformat=text)]
f["----:com.apple.iTunes:LABEL"] = [MP4FreeForm(b"Hidd\xe9n", dataformat=text)]
f.save()
print("made", OUT)
