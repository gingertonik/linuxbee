#!/usr/bin/env python3
"""Builds the fixtures of the second names (a field stored under two of the names it is read
from): Remove Tags may take the second name out, and Undo puts it back.

Run from the repository root:   python3 -I tests/data/tags/make_twohomes.py

Needs the Python package mutagen. The fixtures are committed; this is kept as
the record of exactly what they hold.

Each file holds fields under two of the names the catalogue reads them from,
as other taggers leave them (one writes LABEL, another PUBLISHER; one writes
TRACKTOTAL, another TOTALTRACKS, and some write both). The reader takes the
first name for the field and shows the second as an "other" key.

  twohomes.mp3    basic.mp3: a publisher in TPUB and in a TXXX frame PUBLISHER; a grouping in
                  TIT1 and in GRP1; a musician whose instrument is not ASCII
  twohomes.flac   basic.flac: LABEL and PUBLISHER, TRACKTOTAL and TOTALTRACKS, DISCTOTAL and
                  TOTALDISCS, DATE and YEAR
  twohomes.m4a    basic.m4a: freeform LABEL and publisher, a work (the atom of the work's name),
                  a date atom and a freeform YEAR
  twohomes-org.flac  basic.flac: LABEL and ORGANIZATION, where ORGANIZATION is the name the
                  writer gives a Vorbis Publisher (W-TABLE), so a put-back must not write the
                  field over the second name
"""
import os
import shutil

from mutagen.flac import FLAC
from mutagen.id3 import GRP1, ID3, TIT1, TIT2, TMCL, TPUB, TXXX
from mutagen.mp4 import MP4, MP4FreeForm

HERE = os.path.dirname(os.path.abspath(__file__))
ITUNES = "----:com.apple.iTunes:"


def main():
    target = os.path.join(HERE, "twohomes.mp3")
    shutil.copyfile(os.path.join(HERE, "basic.mp3"), target)
    ID3(target).delete(target)
    t = ID3()
    t.add(TIT2(encoding=3, text=["Two Homes"]))
    t.add(TPUB(encoding=3, text=["First Label"]))
    t.add(TXXX(encoding=3, desc="PUBLISHER", text=["Second Label"]))
    t.add(TIT1(encoding=3, text=["First Grouping"]))
    t.add(GRP1(encoding=3, text=["Second Grouping"]))
    t.add(TMCL(encoding=3, people=[["bodhr\u00e1n", "A Drummer"]]))
    t.save(target, v2_version=4, v1=0)

    target = os.path.join(HERE, "twohomes.flac")
    shutil.copyfile(os.path.join(HERE, "basic.flac"), target)
    f = FLAC(target)
    f.delete()
    f.clear_pictures()
    f = FLAC(target)
    f["TITLE"] = ["Two Homes"]
    f["LABEL"] = ["First Label"]
    f["PUBLISHER"] = ["Second Label"]
    f["TRACKNUMBER"] = ["3"]
    f["TRACKTOTAL"] = ["12"]
    f["TOTALTRACKS"] = ["13"]
    f["DISCNUMBER"] = ["1"]
    f["DISCTOTAL"] = ["2"]
    f["TOTALDISCS"] = ["4"]
    f["DATE"] = ["2001"]
    f["YEAR"] = ["1999"]
    f.save()

    target = os.path.join(HERE, "twohomes.m4a")
    shutil.copyfile(os.path.join(HERE, "basic.m4a"), target)
    m = MP4(target)
    m.delete()
    m = MP4(target)
    m["\xa9nam"] = ["Two Homes"]
    m[ITUNES + "LABEL"] = [MP4FreeForm(b"First Label")]
    m[ITUNES + "publisher"] = [MP4FreeForm(b"Second Label")]
    m["\xa9wrk"] = ["A Work"]
    m["\xa9day"] = ["2001"]
    m[ITUNES + "YEAR"] = [MP4FreeForm(b"1999")]
    m.save()
    target = os.path.join(HERE, "twohomes-org.flac")
    shutil.copyfile(os.path.join(HERE, "basic.flac"), target)
    f = FLAC(target)
    f.delete()
    f.clear_pictures()
    f = FLAC(target)
    f["TITLE"] = ["Two Homes"]
    f["LABEL"] = ["First Label"]
    f["ORGANIZATION"] = ["Second Label"]
    f.save()
    for name in ("twohomes.mp3", "twohomes.flac", "twohomes.m4a", "twohomes-org.flac"):
        print(name, os.path.getsize(os.path.join(HERE, name)))


if __name__ == "__main__":
    main()
