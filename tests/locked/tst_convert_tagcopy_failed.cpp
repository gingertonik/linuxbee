// LOCKED ACCEPTANCE TEST (a failed tag copy removes only the converter's own part file; fix-h2a2e).
// Written by the reviewer, not the builder. The builder makes these pass by changing src/, never
// by editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/convert.md (C-CLEAN, C-TAGCOPY-HOOK). The review of fix-h2a2a,
// faults S (the failure removes the part file by its path) and T (the converter lets go of the
// part file instead of only its lock): another program's file renamed onto the part name while
// the tags were carried was removed, and no test saw it (the reviewer's shim, `pc_convert.sh`).
// `ConvertJob::copyTagsHook` stands in for step 8's tag copy. The encoder is a script that copies
// a fixture. Every file is made here.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include <cstdio>

#include "convert/converter.h"

using namespace linuxbee;

namespace {

QString fixture(const char *name)
{
    return QStringLiteral(LINUXBEE_TEST_DATA "/convert/") + QLatin1String(name);
}

QByteArray bytesOf(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArrayLiteral("<cannot open>");
}

bool put(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

}

class ConvertTagCopyFailedTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void aFileRenamedOntoThePartStays();
    void theHookIsStep8();
    void aFailedCopyOfOurOwnPartRemovesIt();

private:
    ConvertJob job();
    QTemporaryDir m_dir;
    QString m_work;
    int m_counter = 0;
};

void ConvertTagCopyFailedTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = QFileInfo(m_dir.path()).canonicalFilePath() + QStringLiteral("/t%1").arg(++m_counter);
    QVERIFY(QDir().mkpath(m_work));
}

ConvertJob ConvertTagCopyFailedTest::job()
{
    const QString encoder = m_dir.filePath(QStringLiteral("copies.sh"));
    QFile file(encoder);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write("#!/bin/sh\nfor a in \"$@\"; do out=$a; done\ncp '"
            + QFile::encodeName(fixture("tone.mp3")) + "' \"$out\" || exit 1\nexit 0\n");
        file.close();
        file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    ConvertJob j;
    j.source = fixture("tone.flac");
    j.destination = m_work + QStringLiteral("/z.mp3");
    const auto preset = encoderPreset(QStringLiteral("mp3-320"));
    if (preset)
        j.settings = preset->settings;
    j.ffmpegPath = encoder;
    return j;
}

void ConvertTagCopyFailedTest::aFileRenamedOntoThePartStays()
{
    // C-CLEAN: the tag copy fails after another program renamed its own file onto the part name.
    // The failure removes the part file only while the name still names the converter's file:
    // the other program's file stays, whole, and nothing is put in place.
    const QString theirs = m_work + QStringLiteral("/theirs.mp3");
    QVERIFY(put(theirs, "THE USER FILE, keep me"));
    ConvertJob j = job();
    QString partSeen;
    j.copyTagsHook = [&](const QString &partPath) {
        partSeen = partPath;
        if (std::rename(
                QFile::encodeName(theirs).constData(), QFile::encodeName(partPath).constData())
            != 0)
            return QStringLiteral("the rig could not rename");
        return QStringLiteral("the tags could not be written");
    };
    const ConvertResult r = convertFile(j);
    QVERIFY2(!partSeen.isEmpty(), "the hook was not called");
    QCOMPARE(r.status, ConvertResult::Status::Failed);
    QCOMPARE(r.message, QStringLiteral("the tags could not be written"));
    QCOMPARE(bytesOf(partSeen), QByteArray("THE USER FILE, keep me"));
    QVERIFY(!QFileInfo::exists(j.destination));
}

void ConvertTagCopyFailedTest::theHookIsStep8()
{
    // With the hook answering nothing (the tags carried), the conversion goes on and puts the
    // part file in place; the hook saw the part file, not the destination.
    ConvertJob j = job();
    QString partSeen;
    j.copyTagsHook = [&](const QString &partPath) {
        partSeen = partPath;
        return QString();
    };
    const ConvertResult r = convertFile(j);
    QCOMPARE(r.status, ConvertResult::Status::Converted);
    QVERIFY(QFileInfo(partSeen).fileName().startsWith(QStringLiteral(".lbpart-")));
    QCOMPARE(bytesOf(j.destination), bytesOf(fixture("tone.mp3")));
    QVERIFY(!QFileInfo::exists(partSeen));
}

void ConvertTagCopyFailedTest::aFailedCopyOfOurOwnPartRemovesIt()
{
    // Nothing renamed: the converter's own part file goes on the failure, as on every other.
    ConvertJob j = job();
    QString partSeen;
    j.copyTagsHook = [&](const QString &partPath) {
        partSeen = partPath;
        return QStringLiteral("the tags could not be written");
    };
    const ConvertResult r = convertFile(j);
    QCOMPARE(r.status, ConvertResult::Status::Failed);
    QVERIFY(!partSeen.isEmpty());
    QVERIFY(!QFileInfo::exists(partSeen));
    QCOMPARE(QDir(m_work).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
        QStringList());
}

QTEST_GUILESS_MAIN(ConvertTagCopyFailedTest)
#include "tst_convert_tagcopy_failed.moc"
