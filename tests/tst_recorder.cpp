#include "unimon/io/recorder.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace um;

namespace {

Datagram make(const TimeUs pc, const QString &source, const QByteArray &payload)
{
    Datagram d;

    d.pcUs = pc;
    d.source = source;
    d.srcIp = 0xC0A80002;
    d.srcPort = 40000;
    d.dstPort = 12345;
    d.payload = payload;

    return d;
}

} // namespace

class TestRecorder : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { registerDatagramTypes(); }

    void recordedStreamReadsBack()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        const QString path = dir.filePath(QStringLiteral("stream.umrec"));
        Recorder recorder;
        QSignalSpy state(&recorder, &Recorder::stateChanged);

        recorder.start(path, 500);
        QVERIFY(recorder.isRecording());
        QCOMPARE(state.count(), 1);
        QCOMPARE(state[0][0].toBool(), true);

        recorder.write({make(1000, QStringLiteral("udp:12345"), QByteArray("\xD5\xB7\x01\x00", 4)),
                        make(2000, QStringLiteral("hsr:Карта 1"), QByteArray())});
        recorder.write({make(-3, QStringLiteral("x"), QByteArray(1400, 'z'))});
        recorder.stop();

        QCOMPARE(state.count(), 2);
        QCOMPARE(state[1][0].toBool(), false);

        RecordReader reader;
        QString error;

        QVERIFY2(reader.open(path, &error), qPrintable(error));
        QVERIFY(reader.startWallMs() > 0);
        QCOMPARE(reader.startMonoUs(), TimeUs(500));

        Datagram d;

        QVERIFY(reader.next(d));
        QCOMPARE(d.pcUs, TimeUs(1000));
        QCOMPARE(d.source, QStringLiteral("udp:12345"));
        QCOMPARE(d.srcIp, 0xC0A80002u);
        QCOMPARE(int(d.srcPort), 40000);
        QCOMPARE(int(d.dstPort), 12345);
        QCOMPARE(d.payload, QByteArray("\xD5\xB7\x01\x00", 4));

        QVERIFY(reader.next(d));
        QCOMPARE(d.pcUs, TimeUs(2000));
        QCOMPARE(d.source, QStringLiteral("hsr:Карта 1"));
        QVERIFY(d.payload.isEmpty());

        QVERIFY(reader.next(d));
        QCOMPARE(d.pcUs, TimeUs(-3));
        QCOMPARE(d.payload.size(), 1400);

        QVERIFY(!reader.next(d));
        QVERIFY(!reader.damaged());

        /* Оборванный хвост: целые записи читаются, а конец отличим от обычного конца файла. */
        QFile file(path);

        QVERIFY(file.resize(file.size() - 700));

        RecordReader cut;

        QVERIFY(cut.open(path));
        QVERIFY(cut.next(d));
        QVERIFY(cut.next(d));
        QVERIFY(!cut.damaged());
        QVERIFY(!cut.next(d));
        QVERIFY(cut.damaged());
    }

    void foreignFileIsRejected()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("other.bin"));
        QFile file(path);

        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QByteArray(64, 'a'));
        file.close();

        RecordReader reader;
        QString error;

        QVERIFY(!reader.open(path, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!reader.open(dir.filePath(QStringLiteral("missing.umrec")), &error));
    }

    void writingWithoutStartDoesNothing()
    {
        Recorder recorder;
        QSignalSpy state(&recorder, &Recorder::stateChanged);

        recorder.write({make(1, QStringLiteral("x"), QByteArray("abc"))});
        recorder.stop();

        QCOMPARE(state.count(), 0);
    }
};

QTEST_GUILESS_MAIN(TestRecorder)
#include "tst_recorder.moc"
