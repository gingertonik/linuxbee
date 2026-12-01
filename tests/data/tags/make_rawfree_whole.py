#!/usr/bin/env python3
"""Builds tests/data/tags/rawfree_whole.m4a: MPEG-4 freeform items that are not text (R-RAW) whose
other parts a save must keep too (W-RAW: "in the file as it was"), and raw items beside a shown item
of the same name in other letters.

Run from the repository root:   python3 -I tests/data/tags/make_rawfree_whole.py

Needs the Python package mutagen. The fixture is committed; this is kept as the record of exactly
what it holds. It is basic.m4a with these freeform items in Apple's name space:
- MULTI: four data atoms: text "ok text", Latin-1 "caf" E9 (not UTF-8), bytes 01 02 03 marked as
  binary (data type 0), text "second ok";
- MULTI0: two data atoms: bytes 09 08 marked as binary (type 0), then Latin-1 "na" EF "ve" (type 1);
- LOC: Latin-1 "loc" E9 (type 1) with the locale field "enUS" (patched in after mutagen's save; the
  size does not change);
- rawonly: text "shown other" (shown as the other key RAWONLY), and RAWONLY: Latin-1 "only" E9
  (not shown);
- publisher: text "Shown Label" (shown as Publisher), and PUBLISHER: Latin-1 "Hidd" E9 "n" (not
  shown).
"""
from mutagen.mp4 import MP4, MP4FreeForm, AtomDataType
import shutil

SRC = "tests/data/tags/basic.m4a"
OUT = "tests/data/tags/rawfree_whole.m4a"
shutil.copyfile(SRC, OUT)
f = MP4(OUT)
T, B = AtomDataType.UTF8, AtomDataType.IMPLICIT
a = "----:com.apple.iTunes:"
f[a + "MULTI"] = [MP4FreeForm(b"ok text", T), MP4FreeForm(b"caf\xe9", T),
                  MP4FreeForm(b"\x01\x02\x03", B), MP4FreeForm(b"second ok", T)]
f[a + "MULTI0"] = [MP4FreeForm(b"\x09\x08", B), MP4FreeForm(b"na\xefve", T)]
f[a + "LOC"] = [MP4FreeForm(b"loc\xe9", T)]
f[a + "rawonly"] = [MP4FreeForm(b"shown other", T)]
f[a + "RAWONLY"] = [MP4FreeForm(b"only\xe9", T)]
f[a + "publisher"] = [MP4FreeForm(b"Shown Label", T)]
f[a + "PUBLISHER"] = [MP4FreeForm(b"Hidd\xe9n", T)]
f.save()
buf = bytearray(open(OUT, "rb").read())
pat = b"\x00\x00\x00\x14data\x00\x00\x00\x01\x00\x00\x00\x00loc\xe9"
i = buf.find(pat)
assert i > 0 and buf.count(pat) == 1, "LOC not found once"
buf[i + 12:i + 16] = b"enUS"
open(OUT, "wb").write(bytes(buf))
print("made", OUT)
