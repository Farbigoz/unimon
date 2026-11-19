#include "testcapture.h"

#include "unimon/io/recorder.h"

#include <QDir>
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

    void severalFilesArePlannedOnOneAxis()
    {
        using namespace testcapture;

        QTemporaryDir dir;
        const QString a = dir.filePath(QStringLiteral("a.umrec"));
        const QString b = dir.filePath(QStringLiteral("b.umrec"));
        const QString c = dir.filePath(QStringLiteral("c.umrec"));
        Stream stream;

        /*
         * a и b писал один процесс (b - следующий файл нарезки): по монотонным часам
         * b начат через 10,00025 с, календарь сходится с точностью до миллисекунд.
         * c писал другой процесс: его монотонные часы начинаются от его запуска.
         */
        QVERIFY(writeCapture(a, 5 * kSec, kWall, stream.data(5 * kSec, 15 * kSec, kSec)));
        QVERIFY(writeCapture(b, 15 * kSec + 250, kWall + 10003, stream.data(15 * kSec + 250, 20 * kSec, 11 * kSec)));
        QVERIFY(writeCapture(c, 2 * kSec, kWall + 30000, stream.data(2 * kSec, 3 * kSec, 31 * kSec)));

        QVector<CapturePart> parts;
        QString error;

        /* Порядок в списке не важен: файлы встают по времени начала. */
        QVERIFY2(planCaptureFiles({c, a, b}, &parts, &error), qPrintable(error));
        QCOMPARE(parts.size(), 3);
        QCOMPARE(parts[0].path, a);
        QCOMPARE(parts[1].path, b);
        QCOMPARE(parts[2].path, c);
        QCOMPARE(parts[0].offsetUs, TimeUs(0));
        QCOMPARE(parts[0].durationUs, 9 * kSec + 9 * kStep);
        QCOMPARE(parts[0].datagrams, quint64(100));
        QVERIFY(!parts[0].damaged);

        /* Один процесс - точная разница монотонных часов, без миллисекунд календаря. */
        QCOMPARE(parts[1].offsetUs, 10 * kSec + 250);

        /* Другой процесс - по календарю от предыдущего файла. */
        QCOMPARE(parts[2].offsetUs, parts[1].offsetUs + 19997 * 1000);
        QCOMPARE(parts[2].startWallMs, kWall + 30000);

        /* Один файл: только заголовок, ничего не просматривается. */
        QVERIFY2(planCaptureFiles({b}, &parts, &error), qPrintable(error));
        QCOMPARE(parts.size(), 1);
        QCOMPARE(parts[0].offsetUs, TimeUs(0));
        QCOMPARE(parts[0].datagrams, quint64(0));

        /* Повтор файла, даже записанный по-другому. */
        QVERIFY(!planCaptureFiles({a, b, QDir::toNativeSeparators(a)}, &parts, &error));
        QVERIFY2(error.contains(QStringLiteral("дважды")) && error.contains(QStringLiteral("a.umrec")), qPrintable(error));

        /* Файл начат за 4,9 с до конца предыдущего - это не нарезка одного захвата. */
        const QString d = dir.filePath(QStringLiteral("d.umrec"));

        QVERIFY(writeCapture(d, 10 * kSec, kWall + 5000, stream.data(10 * kSec, 11 * kSec, 6 * kSec)));
        QVERIFY(!planCaptureFiles({a, d}, &parts, &error));
        QVERIFY2(error.contains(QStringLiteral("перекрываются")) && error.contains(QStringLiteral("a.umrec"))
                     && error.contains(QStringLiteral("d.umrec")),
                 qPrintable(error));

        /* Перекрытие меньше допуска - неточность часов на стыке. */
        const QString e = dir.filePath(QStringLiteral("e.umrec"));

        QVERIFY(writeCapture(e, 100 * kSec, kWall + 9500, stream.data(100 * kSec, 101 * kSec, 0)));
        QVERIFY2(planCaptureFiles({a, e}, &parts, &error), qPrintable(error));
        QCOMPARE(parts[1].offsetUs, 9500 * 1000);

        /* Не захват в списке - ошибка с именем файла. */
        const QString other = dir.filePath(QStringLiteral("other.bin"));
        QFile file(other);

        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QByteArray(64, 'a'));
        file.close();

        QVERIFY(!planCaptureFiles({a, other}, &parts, &error));
        QVERIFY2(error.startsWith(QStringLiteral("other.bin: ")), qPrintable(error));
        QVERIFY(!planCaptureFiles({}, &parts, &error));
    }

    void mergedCaptureKeepsAxis()
    {
        using namespace testcapture;

        QTemporaryDir dir;
        const QString a = dir.filePath(QStringLiteral("a.umrec"));
        const QString b = dir.filePath(QStringLiteral("b.umrec"));
        const QString merged = dir.filePath(QStringLiteral("merged.umrec"));
        Stream stream;

        QVERIFY(writeCapture(a, 5 * kSec, kWall, stream.data(5 * kSec, 6 * kSec, kSec)));
        QVERIFY(writeCapture(b, 3 * kSec, kWall + 20000, stream.data(3 * kSec, 4 * kSec, 21 * kSec)));

        QVector<CapturePart> parts;
        QString error;

        QVERIFY2(planCaptureFiles({a, b}, &parts, &error), qPrintable(error));
        QVERIFY2(writeMergedCapture(parts, merged, &error), qPrintable(error));

        RecordReader reader;
        Datagram d;
        QVector<TimeUs> times;

        QVERIFY(reader.open(merged));
        QCOMPARE(reader.startWallMs(), kWall);
        QCOMPARE(reader.startMonoUs(), 5 * kSec);

        while (reader.next(d)) {
            times.append(d.pcUs);
        }

        QVERIFY(!reader.damaged());
        QCOMPARE(times.size(), 20);
        QCOMPARE(times[0], 5 * kSec);
        QCOMPARE(times[9], 5 * kSec + 9 * kStep);
        QCOMPARE(times[10], 25 * kSec); // b: 20 с от начала a по календарю
        QCOMPARE(times[19], 25 * kSec + 9 * kStep);

        /* Время приёма без разбора записи - для просмотра файла. */
        TimeUs pc = 0;

        QVERIFY(reader.open(merged));
        QVERIFY(reader.nextTime(pc));
        QCOMPARE(pc, 5 * kSec);
    }
};

QTEST_GUILESS_MAIN(TestRecorder)
#include "tst_recorder.moc"
