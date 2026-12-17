// LOCKED ACCEPTANCE TEST (M-MATCH, files with no Disc# on a release of several discs). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this file.
// A test believed to be wrong is reported, with the reason, and left alone.
//
// The finding: logs/security-audit-2026-12-16.md, "Disc misfiling" (mbmatch.cpp:56; measured by the
// auditor, not re-run). M-MATCH gives a file with no Disc# the 3 points of its number on disc 1. On a
// release of two discs, the second disc's files, untagged but for their numbers, go to disc 1's
// tracks, and M-CHANGES then writes disc 1's titles and Disc# 1 into them. Expected values:
// docs/spec/auto-tag.md (M-MATCH, as changed by this package). Every earlier row of tst_musicbrainz
// holds under the new rule unchanged.
#include <QtTest>

#include "autotag/musicbrainz.h"

using namespace linuxbee;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

// Two discs of three tracks. Disc 1 runs 200, 260, 320 s; disc 2 runs 230, 290, 350 s, so that a
// length within 3 s points at one disc only.
Release twoDiscs()
{
    Release r;
    r.ok = true;
    r.title = s(u"Double");
    r.discCount = 2;
    const int lengths[2][3] = { { 200, 260, 320 }, { 230, 290, 350 } };
    for (int disc = 1; disc <= 2; ++disc)
        for (int pos = 1; pos <= 3; ++pos) {
            ReleaseTrack t;
            t.disc = disc;
            t.position = pos;
            t.title = QStringLiteral("%1-%2 Title").arg(QChar(disc == 1 ? u'A' : u'B')).arg(pos);
            t.lengthMs = lengths[disc - 1][pos - 1] * 1000;
            r.tracks.append(t);
        }
    return r;
}

LocalTrack file(int number, int seconds, const QString &title = {})
{
    LocalTrack t;
    t.path = QStringLiteral("/m/%1.flac").arg(number);
    t.tags.fields.insert(s(u"Track#"), { QString::number(number) });
    if (!title.isEmpty())
        t.tags.fields.insert(s(u"Title"), { title });
    t.tags.audio.durationMs = seconds * 1000;
    return t;
}

}

class AutoTagDiscsTest : public QObject {
    Q_OBJECT
private slots:
    void secondDiscFilesByLengthGoToTheSecondDisc();
    void numbersAloneOnSeveralDiscsMatchNothing();
    void oneDiscNumbersAloneStillMatch();
    void theChangesNameTheRightDisc();
    void aDiscCountOfNothingStillSeesTwoDiscs();
};

void AutoTagDiscsTest::secondDiscFilesByLengthGoToTheSecondDisc()
{
    // Disc 2's files alone, no Disc#, no title: their numbers and their lengths.
    const Release r = twoDiscs();
    const QList<TrackMatch> m = matchTracks({ file(1, 230), file(2, 290), file(3, 350) }, r);
    QCOMPARE(m.size(), 3);
    // Indexes 3, 4, 5 are disc 2. 931e1b1 gives 0, 1, 2 (disc 1, 3 points each).
    QCOMPARE(m.at(0).releaseTrack, 3);
    QCOMPARE(m.at(1).releaseTrack, 4);
    QCOMPARE(m.at(2).releaseTrack, 5);
    for (const TrackMatch &one : m)
        QCOMPARE(one.score, 5); // the number, with the length: 3 + 2
}

void AutoTagDiscsTest::numbersAloneOnSeveralDiscsMatchNothing()
{
    // No Disc#, no title, no length: nothing says which disc. No guess is written.
    const Release r = twoDiscs();
    const QList<TrackMatch> m = matchTracks({ file(1, 0), file(2, 0) }, r);
    QCOMPARE(m.size(), 2);
    for (const TrackMatch &one : m) {
        QCOMPARE(one.releaseTrack, -1);
        QCOMPARE(one.score, 0);
    }
}

void AutoTagDiscsTest::oneDiscNumbersAloneStillMatch()
{
    // A release of one disc: a file with no Disc# is disc 1, as before, on its number alone.
    Release r = twoDiscs();
    r.discCount = 1;
    r.tracks = r.tracks.mid(0, 3);
    const QList<TrackMatch> m = matchTracks({ file(2, 0) }, r);
    QCOMPARE(m.first().releaseTrack, 1);
    QCOMPARE(m.first().score, 3);
}

void AutoTagDiscsTest::theChangesNameTheRightDisc()
{
    const Release r = twoDiscs();
    const LocalTrack f = file(1, 230);
    const QList<TrackMatch> m = matchTracks({ f }, r);
    QCOMPARE(m.first().releaseTrack, 3);
    const TagChanges c = releaseTagChanges(f.tags, r, m.first().releaseTrack, AutoTagOptions {});
    QCOMPARE(c.fields.value(s(u"Disc#")), QStringList { s(u"2") });
    QCOMPARE(c.fields.value(s(u"Title")), QStringList { s(u"B-1 Title") });
}

void AutoTagDiscsTest::aDiscCountOfNothingStillSeesTwoDiscs()
{
    // "Several discs" is the release's tracks, not its disc count, which a parse can leave 0.
    Release r = twoDiscs();
    r.discCount = 0;
    const QList<TrackMatch> m = matchTracks({ file(1, 0), file(2, 0) }, r);
    for (const TrackMatch &one : m)
        QCOMPARE(one.releaseTrack, -1);
}

QTEST_MAIN(AutoTagDiscsTest)
#include "tst_autotag_discs.moc"
