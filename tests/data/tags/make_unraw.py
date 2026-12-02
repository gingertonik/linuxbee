#!/usr/bin/env python3
"""Builds the tests/data/tags/unraw_* fixtures: files whose entries a Remove Tags (All tags) and an
Undo must give back whole (tag-undo.md, UN-RAW): hidden second entries of a field, a hidden total,
several frames of one field, and names in their own spelling.

Run from the repository root:   python3 -I tests/data/tags/make_unraw.py

Needs the Python package mutagen. The fixtures are committed; this is kept as the record of exactly
what they hold. Each is a copy of a basic.* fixture with:
- unraw_length.m4a: freeform ~length "4:09", and a freeform BPM "88", "0" beside the tmpo atom;
- unraw_disctotal.flac: DISCNUMBER 1, DISCTOTAL 3 and TOTALDISCS 3;
- unraw_tracktotal.mp3 (ID3v2.4): TRCK "2/12" and TXXX:TRACKTOTAL "9";
- unraw_lyrics.mp3 (ID3v2.4): three USLT frames with the same text, languages XXX, eng and xxx;
- unraw_spelling.m4a: freeform mykey "small" and "MusicBrainz Album Id" "abc";
- unraw_txxx23.mp3 (ID3v2.3): TXXX:mykey "small", "two" and COMM in German described "note";
- unraw_spelling.wv: APEv2 MyKey "small" and Disc "1/3";
- unraw_spelling.ogg: mykey "small".
"""
import os
import shutil

from mutagen.flac import FLAC
from mutagen.id3 import COMM, ID3, TRCK, TXXX, USLT
from mutagen.mp4 import MP4, MP4FreeForm
from mutagen.oggvorbis import OggVorbis
from mutagen.wavpack import WavPack

D = "tests/data/tags"


def cp(src, name):
    target = os.path.join(D, name)
    shutil.copyfile(os.path.join(D, src), target)
    return target


a = "----:com.apple.iTunes:"
t = cp("basic.m4a", "unraw_length.m4a")
m = MP4(t)
m[a + "~length"] = [MP4FreeForm(b"4:09")]
m[a + "BPM"] = [MP4FreeForm(b"88"), MP4FreeForm(b"0")]
m.save()

t = cp("basic.flac", "unraw_disctotal.flac")
f = FLAC(t)
f["DISCNUMBER"] = ["1"]
f["DISCTOTAL"] = ["3"]
f["TOTALDISCS"] = ["3"]
f.save()

t = cp("basic.mp3", "unraw_tracktotal.mp3")
i = ID3(t)
i.add(TRCK(encoding=3, text=["2/12"]))
i.add(TXXX(encoding=3, desc="TRACKTOTAL", text=["9"]))
i.save(t, v2_version=4)

t = cp("basic.mp3", "unraw_lyrics.mp3")
i = ID3(t)
i.delall("USLT")
for lang in ("XXX", "eng", "xxx"):
    i.add(USLT(encoding=3, lang=lang, desc="", text="la la la"))
i.save(t, v2_version=4)

t = cp("basic.m4a", "unraw_spelling.m4a")
m = MP4(t)
m[a + "mykey"] = [MP4FreeForm(b"small")]
m[a + "MusicBrainz Album Id"] = [MP4FreeForm(b"abc")]
m.save()

t = cp("basic.mp3", "unraw_txxx23.mp3")
i = ID3(t)
i.add(TXXX(encoding=3, desc="mykey", text=["small", "two"]))
i.add(COMM(encoding=3, lang="deu", desc="note", text=["hallo"]))
i.save(t, v2_version=3)

t = cp("basic.wv", "unraw_spelling.wv")
w = WavPack(t)
if w.tags is None:
    w.add_tags()
w.tags["MyKey"] = "small"
w.tags["Disc"] = "1/3"
w.save()

t = cp("basic.ogg", "unraw_spelling.ogg")
o = OggVorbis(t)
o["mykey"] = ["small"]
o.save()

for n in sorted(x for x in os.listdir(D) if x.startswith("unraw_")):
    print(n, os.path.getsize(os.path.join(D, n)))
