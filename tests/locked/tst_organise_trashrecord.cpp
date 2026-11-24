// LOCKED ACCEPTANCE TEST (the Path of the record Organise rewrites; fix-h2b). Written by the
// reviewer, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/organise.md (O-REPLACED) and Trash F3 of the audit. A trash at the
// top of a disk writes Path from the disk's top, so the waiting folder can lead it. The function is
// pure: text in, text out; nothing is read or written here.
#include <QtTest>

#include "organise/trashrecord.h"

class OrganiseTrashRecordTest : public QObject {
    Q_OBJECT
private slots:
    void thePathOnly_data();
    void thePathOnly();
};

void OrganiseTrashRecordTest::thePathOnly_data()
{
    QTest::addColumn<QByteArray>("record");
    QTest::addColumn<QByteArray>("want");
    const QByteArray date("DeletionDate=2026-11-13T12:00:00\n");
    QTest::newRow("at the top of a disk")
        << QByteArray("[Trash Info]\nPath=.linuxbee-replaced-1/x.mp3\n") + date
        << QByteArray("[Trash Info]\nPath=x.mp3\n") + date;
    QTest::newRow("at the top of a disk, in a folder")
        << QByteArray("[Trash Info]\nPath=music/a/.linuxbee-replaced-1/x.mp3\n") + date
        << QByteArray("[Trash Info]\nPath=music/a/x.mp3\n") + date;
    QTest::newRow("in the home trash")
        << QByteArray("[Trash Info]\nPath=/m/out/.linuxbee-replaced-1/x.mp3\n") + date
        << QByteArray("[Trash Info]\nPath=/m/out/x.mp3\n") + date;
    QTest::newRow("only a whole folder of that name")
        << QByteArray("[Trash Info]\nPath=/m/.linuxbee-replaced-12/.linuxbee-replaced-1x/x.mp3\n")
            + date
        << QByteArray("[Trash Info]\nPath=/m/.linuxbee-replaced-12/.linuxbee-replaced-1x/x.mp3\n")
            + date;
    QTest::newRow("only the Path line")
        << QByteArray(
               "[Trash "
               "Info]\nX-Note=/a/.linuxbee-replaced-1/b\nPath=/a/.linuxbee-replaced-1/b.mp3\n")
            + date
        << QByteArray("[Trash Info]\nX-Note=/a/.linuxbee-replaced-1/b\nPath=/a/b.mp3\n") + date;
}

void OrganiseTrashRecordTest::thePathOnly()
{
    QFETCH(QByteArray, record);
    QFETCH(QByteArray, want);
    QCOMPARE(
        linuxbee::organise::recordWithTargetPath(record, QByteArrayLiteral(".linuxbee-replaced-1")),
        want);
}

QTEST_APPLESS_MAIN(OrganiseTrashRecordTest)
#include "tst_organise_trashrecord.moc"
