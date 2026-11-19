#include "testcapture.h"

#include "unimon/core/ingest.h"
#include "unimon/core/registry.h"
#include "unimon/io/recorder.h"

#include <QDir>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace um;

namespace {

constexpr int kHeaderSize = 32; // заголовок файла UMREC2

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

/* count датаграмм через step мкс от from; нагрузка - номер датаграммы и size байт. */
QVector<Datagram> series(const int count, const TimeUs from, const TimeUs step, const int size = 16)
{
    QVector<Datagram> out;

    for (int i = 0; i < count; i++) {
        QByteArray payload = QByteArray::number(i);

        payload.append(QByteArray(qMax(0, size - payload.size()), char('a' + i % 7)));
        out.append(make(from + i * step, QStringLiteral("udp:12345"), payload));
    }

    return out;
}

bool writeFile(const QString &path, const QVector<Datagram> &batch, const RecordCodec codec = RecordCodec::Zlib)
{
    Recorder recorder;

    recorder.setCodec(codec);
    recorder.start(path, 0);
    recorder.write(batch);
    recorder.stop();

    return QFileInfo(path).size() > kHeaderSize;
}

/* Всё, что читается подряд, и испорчен ли файл. */
QVector<Datagram> readAll(const QString &path, bool *damaged = nullptr)
{
    QVector<Datagram> out;
    RecordReader reader;
    Datagram d;

    if (reader.open(path)) {
        while (reader.next(d)) {
            out.append(d);
        }
    }

    if (damaged) {
        *damaged = reader.damaged();
    }

    return out;
}

bool same(const Datagram &a, const Datagram &b)
{
    return a.pcUs == b.pcUs && a.source == b.source && a.srcIp == b.srcIp && a.srcPort == b.srcPort
           && a.dstPort == b.dstPort && a.payload == b.payload;
}

bool sameBlocks(const QVector<RecordBlock> &a, const QVector<RecordBlock> &b)
{
    if (a.size() != b.size()) {
        return false;
    }

    for (int i = 0; i < a.size(); i++) {
        if (a[i].offset != b[i].offset || a[i].storedBytes != b[i].storedBytes || a[i].rawBytes != b[i].rawBytes
            || a[i].records != b[i].records || a[i].firstUs != b[i].firstUs || a[i].lastUs != b[i].lastUs) {
            return false;
        }
    }

    return true;
}

bool copyPrefix(const QString &from, const QString &to, const qint64 bytes, const QByteArray &tail = QByteArray())
{
    QFile in(from);
    QFile out(to);

    return in.open(QIODevice::ReadOnly) && out.open(QIODevice::WriteOnly | QIODevice::Truncate)
           && out.write(in.read(bytes)) == bytes && out.write(tail) == tail.size();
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
        QCOMPARE(recorder.position(), qint64(kHeaderSize));

        recorder.write({make(1000, QStringLiteral("udp:12345"), QByteArray("\xD5\xB7\x01\x00", 4)),
                        make(2000, QStringLiteral("hsr:Карта 1"), QByteArray())});
        recorder.write({make(-3, QStringLiteral("x"), QByteArray(1400, 'z'))});

        /* Блок ещё в памяти: на диске только заголовок, а размер для пределов учитывает и блок. */
        QCOMPARE(recorder.position(), qint64(kHeaderSize));
        QVERIFY(recorder.size() > kHeaderSize + 1400);
        QCOMPARE(recorder.records(), quint64(3));

        recorder.stop();

        QCOMPARE(state.count(), 2);
        QCOMPARE(state[1][0].toBool(), false);
        QVERIFY(state[1][2].toString().isEmpty());
        QCOMPARE(recorder.position(), qint64(-1));

        RecordReader reader;
        QString error;

        QVERIFY2(reader.open(path, &error), qPrintable(error));
        QCOMPARE(reader.version(), 2);
        QVERIFY(reader.header().codec == RecordCodec::Zlib);
        QVERIFY(reader.startWallMs() > 0);
        QCOMPARE(reader.startMonoUs(), TimeUs(500));
        QVERIFY(reader.hasIndex());
        QVERIFY(!reader.tailDamaged());
        QCOMPARE(reader.blocks().size(), 1);
        QCOMPARE(reader.blocks()[0].offset, qint64(kHeaderSize));
        QCOMPARE(reader.blocks()[0].records, 3u);
        QCOMPARE(reader.blocks()[0].firstUs, TimeUs(-3));
        QCOMPARE(reader.blocks()[0].lastUs, TimeUs(2000));
        QVERIFY(reader.blocks()[0].storedBytes < reader.blocks()[0].rawBytes); // 1400 одинаковых байт сжимаются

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
        QCOMPARE(d.payload, QByteArray(1400, 'z'));

        QVERIFY(!reader.next(d));
        QVERIFY(!reader.damaged());

        /* Заголовок отдельно - без оглавления. */
        RecordHeader header;

        QVERIFY(RecordReader::readHeader(path, &header));
        QCOMPARE(header.version, 2);
        QCOMPARE(header.startMonoUs, TimeUs(500));
        QCOMPARE(header.startWallMs, reader.startWallMs());
    }

    /* Блок закрывается на секунде данных по времени приёма и на 256 КБ записей. */
    void blocksBySizeAndTime()
    {
        QTemporaryDir dir;
        const QString byTime = dir.filePath(QStringLiteral("time.umrec"));
        const QString bySize = dir.filePath(QStringLiteral("size.umrec"));

        /* 35 датаграмм через 100 мс: по 10 в блоке, в последнем - 5. */
        const QVector<Datagram> slow = series(35, 7 * kBlockSpanUs, kBlockSpanUs / 10);

        QVERIFY(writeFile(byTime, slow));

        RecordReader reader;

        QVERIFY(reader.open(byTime));
        QCOMPARE(reader.blocks().size(), 4);

        for (int i = 0; i < 4; i++) {
            const RecordBlock &b = reader.blocks()[i];

            QCOMPARE(b.records, i < 3 ? 10u : 5u);
            QCOMPARE(b.firstUs, slow[i * 10].pcUs);
            QCOMPARE(b.lastUs, slow[i * 10 + int(b.records) - 1].pcUs);
            QVERIFY(b.lastUs - b.firstUs < kBlockSpanUs);

            if (i > 0) {
                QCOMPARE(b.offset, reader.blocks()[i - 1].end());
            }
        }

        /* 300 датаграмм по 2000 байт в одно мгновение: блоки по объёму. */
        const QVector<Datagram> burst = series(300, 0, 0, 2000);
        const int recordSize = 4 + 18 + 9 + 2000;

        QVERIFY(writeFile(bySize, burst));
        QVERIFY(reader.open(bySize));
        QCOMPARE(reader.blocks().size(), 3);

        for (int i = 0; i < 2; i++) {
            QVERIFY(reader.blocks()[i].rawBytes >= quint32(kBlockRawBytes));
            QVERIFY(reader.blocks()[i].rawBytes < quint32(kBlockRawBytes + recordSize));
        }

        QCOMPARE(reader.blocks()[0].records + reader.blocks()[1].records + reader.blocks()[2].records, 300u);

        const QVector<Datagram> back = readAll(bySize);

        QCOMPARE(back.size(), 300);

        for (int i = 0; i < back.size(); i++) {
            QVERIFY(same(back[i], burst[i]));
        }

        /* Записи блока целиком и переход к блоку. */
        QVector<Datagram> block;
        Datagram d;

        QVERIFY(reader.open(byTime));
        QVERIFY(reader.readBlock(2, &block));
        QCOMPARE(block.size(), 10);
        QVERIFY(same(block.first(), slow[20]));
        QVERIFY(same(block.last(), slow[29]));

        /* После блока чтение подряд идёт со следующего. */
        QVERIFY(reader.next(d));
        QVERIFY(same(d, slow[30]));

        QVERIFY(reader.seekBlock(1));
        QVERIFY(reader.next(d));
        QVERIFY(same(d, slow[10]));
        QVERIFY(reader.seekBlock(4));
        QVERIFY(!reader.next(d));
        QVERIFY(!reader.damaged());
        QVERIFY(!reader.seekBlock(5));
        QVERIFY(!reader.readBlock(4, &block));
    }

    /* Начатый блок закрывается по таймеру, даже если данных больше нет: идущий файл читается. */
    void timerFlushesPartialBlock()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("live.umrec"));
        Recorder recorder;

        recorder.start(path, 0);
        recorder.write({make(10, QStringLiteral("udp:1"), QByteArray("one"))});
        QCOMPARE(recorder.position(), qint64(kHeaderSize));

        QElapsedTimer timer;

        timer.start();
        QTRY_VERIFY_WITH_TIMEOUT(recorder.position() > kHeaderSize, 5000);
        QVERIFY(timer.elapsed() >= kBlockFlushMs - 100);

        bool damaged = true;
        RecordReader reader;

        QVERIFY(reader.open(path));
        QVERIFY(!reader.hasIndex());
        QCOMPARE(reader.blocks().size(), 1);

        const QVector<Datagram> back = readAll(path, &damaged);

        QCOMPARE(back.size(), 1);
        QCOMPARE(back[0].payload, QByteArray("one"));
        QVERIFY(!damaged);

        /* Следующие записи - в новый блок; закрытие дописывает и его, и оглавление. */
        recorder.write({make(20, QStringLiteral("udp:1"), QByteArray("two"))});
        recorder.closeBlock();
        QCOMPARE(readAll(path).size(), 2);
        recorder.stop();

        QVERIFY(reader.open(path));
        QVERIFY(reader.hasIndex());
        QCOMPARE(reader.blocks().size(), 2);
    }

    /* Оглавление из концовки совпадает с найденным проходом; файл без оглавления (авария) читается весь. */
    void trailerMatchesScan()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("full.umrec"));
        const QString crash = dir.filePath(QStringLiteral("crash.umrec"));
        const QString cutTrailer = dir.filePath(QStringLiteral("cut-trailer.umrec"));
        const QString rebuilt = dir.filePath(QStringLiteral("rebuilt.umrec"));
        const QVector<Datagram> data = series(50, 0, kBlockSpanUs / 4);

        QVERIFY(writeFile(path, data));

        RecordReader full;

        QVERIFY(full.open(path));
        QVERIFY(full.hasIndex());
        QCOMPARE(full.blocks().size(), 13);

        const qint64 dataEnd = full.blocks().last().end();

        /* Оборвано ровно на границе блока - как после аварии: всё читается, файл не испорчен. */
        QVERIFY(copyPrefix(path, crash, dataEnd));

        RecordReader scanned;
        bool damaged = true;

        QVERIFY(scanned.open(crash));
        QVERIFY(!scanned.hasIndex());
        QVERIFY(!scanned.tailDamaged());
        QVERIFY(sameBlocks(scanned.blocks(), full.blocks()));
        QCOMPARE(readAll(crash, &damaged).size(), 50);
        QVERIFY(!damaged);

        /* Оглавление оборвано: данные целы, но файл оборван - это видно. */
        QVERIFY(copyPrefix(path, cutTrailer, QFileInfo(path).size() - 5));
        QVERIFY(scanned.open(cutTrailer));
        QVERIFY(!scanned.hasIndex());
        QVERIFY(scanned.tailDamaged());
        QVERIFY(sameBlocks(scanned.blocks(), full.blocks()));
        QCOMPARE(readAll(cutTrailer, &damaged).size(), 50);
        QVERIFY(damaged);

        /* Начало файла с дописанным оглавлением - целый файл (так сохраняется идущий захват). */
        const QVector<RecordBlock> first(full.blocks().mid(0, 5));

        QVERIFY(copyPrefix(path, rebuilt, first.last().end(), recordTrailer(first, first.last().end())));
        QVERIFY(scanned.open(rebuilt));
        QVERIFY(scanned.hasIndex());
        QVERIFY(sameBlocks(scanned.blocks(), first));

        const QVector<Datagram> back = readAll(rebuilt, &damaged);
        int expected = 0;

        for (const RecordBlock &b : first) {
            expected += int(b.records);
        }

        QCOMPARE(back.size(), expected);
        QVERIFY(same(back.last(), data[expected - 1]));
        QVERIFY(!damaged);
    }

    /* Оборванный последний блок и блок с неверной контрольной суммой кончают читаемую часть. */
    void damagedBlocksEndReadablePart()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("ok.umrec"));
        const QString cut = dir.filePath(QStringLiteral("cut.umrec"));
        const QString bad = dir.filePath(QStringLiteral("bad.umrec"));
        const QVector<Datagram> data = series(40, 0, kBlockSpanUs / 10);

        QVERIFY(writeFile(path, data));

        RecordReader reader;

        QVERIFY(reader.open(path));
        QCOMPARE(reader.blocks().size(), 4);

        const QVector<RecordBlock> blocks = reader.blocks();
        bool damaged = false;

        /* Обрыв посреди последнего блока: первые три блока, файл испорчен. */
        QVERIFY(copyPrefix(path, cut, blocks[3].offset + kBlockHeaderSize + 3));
        QVERIFY(reader.open(cut));
        QCOMPARE(reader.blocks().size(), 3);
        QVERIFY(reader.tailDamaged());

        QVector<Datagram> back = readAll(cut, &damaged);

        QCOMPARE(back.size(), 30);
        QVERIFY(same(back.last(), data[29]));
        QVERIFY(damaged);

        /* Испорчен байт данных второго блока: читается первый, дальше порча. */
        QVERIFY(QFile::copy(path, bad));

        {
            QFile file(bad);

            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.seek(blocks[1].offset + kBlockHeaderSize + 2));

            const char byte = file.read(1).at(0);

            QVERIFY(file.seek(blocks[1].offset + kBlockHeaderSize + 2));
            QVERIFY(file.putChar(char(byte ^ 0x5A)));
        }

        QVERIFY(reader.open(bad));
        QVERIFY(reader.hasIndex()); // оглавление цело
        QCOMPARE(reader.blocks().size(), 4);

        back = readAll(bad, &damaged);
        QCOMPARE(back.size(), 10);
        QVERIFY(damaged);

        /* По блокам испорченный пропускается: остальные целы. */
        QVector<Datagram> block;

        QVERIFY(reader.open(bad));
        QVERIFY(reader.readBlock(0, &block));
        QVERIFY(!reader.readBlock(1, &block));
        QVERIFY(block.isEmpty());
        QVERIFY(reader.damaged());
        QVERIFY(reader.readBlock(3, &block));
        QVERIFY(same(block.last(), data[39]));
        QVERIFY(!reader.damaged());
        QVERIFY(reader.seekBlock(2));

        Datagram d;

        QVERIFY(reader.next(d));
        QVERIFY(same(d, data[20]));

        /* Испорченный заголовок блока без оглавления: проход останавливается на нём. */
        QVERIFY(copyPrefix(bad, cut, blocks[3].end()));

        {
            QFile file(cut);

            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.seek(blocks[2].offset + 5));
            QVERIFY(file.putChar('\x7F'));
        }

        QVERIFY(reader.open(cut));
        QCOMPARE(reader.blocks().size(), 2);
        QVERIFY(reader.tailDamaged());
    }

    void emptyAndHeaderOnlyFiles()
    {
        QTemporaryDir dir;
        const QString empty = dir.filePath(QStringLiteral("empty.umrec"));
        const QString headerOnly = dir.filePath(QStringLiteral("header.umrec"));
        Recorder recorder;

        recorder.start(empty, 77);
        recorder.stop();

        RecordReader reader;
        Datagram d;

        QVERIFY(reader.open(empty));
        QVERIFY(reader.hasIndex());
        QVERIFY(reader.blocks().isEmpty());
        QCOMPARE(reader.startMonoUs(), TimeUs(77));
        QVERIFY(!reader.next(d));
        QVERIFY(!reader.damaged());

        /* Авария до первого блока: только заголовок - пустой целый файл. */
        QVERIFY(copyPrefix(empty, headerOnly, kHeaderSize));
        QVERIFY(reader.open(headerOnly));
        QVERIFY(!reader.hasIndex());
        QVERIFY(!reader.tailDamaged());
        QVERIFY(!reader.next(d));
        QVERIFY(!reader.damaged());

        /* Пустой файл как захват. */
        Registry registry;
        Ingest ingest(&registry);
        CaptureFileInfo info;
        QString error;

        QVERIFY2(loadCaptureFile(empty, &registry, &ingest, &info, &error), qPrintable(error));
        QCOMPARE(info.datagrams, quint64(0));
        QVERIFY(!info.damaged);
    }

    void codecNone()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("plain.umrec"));
        const QVector<Datagram> data = series(25, 0, kBlockSpanUs / 10, 100);

        QVERIFY(writeFile(path, data, RecordCodec::None));

        RecordReader reader;

        QVERIFY(reader.open(path));
        QVERIFY(reader.header().codec == RecordCodec::None);
        QCOMPARE(reader.blocks().size(), 3);

        for (const RecordBlock &b : reader.blocks()) {
            QCOMPARE(b.storedBytes, b.rawBytes);
        }

        const QVector<Datagram> back = readAll(path);

        QCOMPARE(back.size(), 25);
        QVERIFY(same(back[13], data[13]));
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

        /* Сжатие, которого эта версия не знает: понятный отказ. */
        const QString future = dir.filePath(QStringLiteral("future.umrec"));

        QVERIFY(writeFile(future, series(3, 0, 1)));

        {
            QFile f(future);

            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.seek(24));
            QVERIFY(f.putChar('\x02'));
        }

        QVERIFY(!reader.open(future, &error));
        QVERIFY2(error.contains(QStringLiteral("код 2")), qPrintable(error));
    }

    void writingWithoutStartDoesNothing()
    {
        Recorder recorder;
        QSignalSpy state(&recorder, &Recorder::stateChanged);

        recorder.write({make(1, QStringLiteral("x"), QByteArray("abc"))});
        recorder.closeBlock();
        recorder.stop();

        QCOMPARE(state.count(), 0);
        QCOMPARE(recorder.recorded().bytes, qint64(-1));
    }

    /* Файлы прежнего формата читаются как раньше, вместе с обрывом. */
    void umrec1StillReadable()
    {
        using namespace testcapture;

        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("old.umrec"));
        const QVector<Datagram> data = {make(1000, QStringLiteral("udp:12345"), QByteArray("\xD5\xB7\x01\x00", 4)),
                                        make(2000, QStringLiteral("hsr:Карта 1"), QByteArray()),
                                        make(-3, QStringLiteral("x"), QByteArray(1400, 'z'))};

        QVERIFY(writeCaptureV1(path, 500, kWall, data));

        RecordReader reader;
        Datagram d;

        QVERIFY(reader.open(path));
        QCOMPARE(reader.version(), 1);
        QCOMPARE(reader.startWallMs(), kWall);
        QCOMPARE(reader.startMonoUs(), TimeUs(500));
        QVERIFY(reader.blocks().isEmpty());
        QVERIFY(!reader.seekBlock(0));

        for (const Datagram &expected : data) {
            QVERIFY(reader.next(d));
            QVERIFY(same(d, expected));
        }

        QVERIFY(!reader.next(d));
        QVERIFY(!reader.damaged());

        /* Оборванный хвост: целые записи читаются, а конец отличим от обычного конца файла. */
        QFile file(path);

        QVERIFY(file.resize(file.size() - 700));

        bool damaged = false;

        QCOMPARE(readAll(path, &damaged).size(), 2);
        QVERIFY(damaged);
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

    /* Файлы обоих форматов вперемешку - один захват; общий файл пишется в UMREC2. */
    void mixedFormatsMergeIntoUmrec2()
    {
        using namespace testcapture;

        QTemporaryDir dir;
        const QString a = dir.filePath(QStringLiteral("a.umrec"));
        const QString b = dir.filePath(QStringLiteral("b.umrec"));
        const QString merged = dir.filePath(QStringLiteral("merged.umrec"));
        Stream stream;
        const QVector<Datagram> schema = stream.schema(5 * kSec, kSec);

        QVERIFY(writeCaptureV1(a, 5 * kSec, kWall, schema + stream.data(5 * kSec, 6 * kSec, kSec)));
        QVERIFY(writeCapture(b, 3 * kSec, kWall + 20000, stream.data(3 * kSec, 4 * kSec, 21 * kSec)));

        QVector<CapturePart> parts;
        QString error;

        QVERIFY2(planCaptureFiles({b, a}, &parts, &error), qPrintable(error));
        QCOMPARE(parts[0].path, a);
        QCOMPARE(parts[0].datagrams, quint64(10 + schema.size()));
        QCOMPARE(parts[0].durationUs, 9 * kStep);
        QCOMPARE(parts[1].path, b);
        QCOMPARE(parts[1].offsetUs, 20 * kSec);
        QCOMPARE(parts[1].datagrams, quint64(10));
        QCOMPARE(parts[1].durationUs, 9 * kStep);

        /* Разобранный из частей захват и из общего файла - одно и то же. */
        Registry fromParts;
        Ingest ingestParts(&fromParts);
        CaptureFileInfo info;

        QVERIFY2(loadCaptureParts(parts, &fromParts, &ingestParts, &info, &error), qPrintable(error));
        QCOMPARE(info.parts.size(), 2);
        QVERIFY(!info.damaged);

        QVERIFY2(writeMergedCapture(parts, merged, &error), qPrintable(error));

        RecordReader reader;
        Datagram d;
        QVector<TimeUs> times;

        QVERIFY(reader.open(merged));
        QCOMPARE(reader.version(), 2);
        QVERIFY(reader.hasIndex());
        QCOMPARE(reader.startWallMs(), kWall);
        QCOMPARE(reader.startMonoUs(), 5 * kSec);

        while (reader.next(d)) {
            times.append(d.pcUs);
        }

        QVERIFY(!reader.damaged());
        QCOMPARE(times.size(), schema.size() + 20);
        QCOMPARE(times.first(), 5 * kSec);
        QCOMPARE(times[schema.size() + 9], 5 * kSec + 9 * kStep);
        QCOMPARE(times[schema.size() + 10], 25 * kSec); // b: 20 с от начала a по календарю
        QCOMPARE(times.last(), 25 * kSec + 9 * kStep);

        Registry fromMerged;
        Ingest ingestMerged(&fromMerged);
        CaptureFileInfo mergedInfo;

        QVERIFY2(loadCaptureFile(merged, &fromMerged, &ingestMerged, &mergedInfo, &error), qPrintable(error));
        QCOMPARE(mergedInfo.datagrams, info.datagrams);
        QCOMPARE(mergedInfo.durationUs, info.durationUs);

        const int adc = fromParts.findSignal(kAdc);

        QVERIFY(adc >= 0);
        QCOMPARE(fromMerged.signal(fromMerged.findSignal(kAdc)).series.size(), fromParts.signal(adc).series.size());

        /* Время приёма без разбора записи - для просмотра файла. */
        TimeUs pc = 0;

        QVERIFY(reader.open(merged));
        QVERIFY(reader.nextTime(pc));
        QCOMPARE(pc, 5 * kSec);

        /* Перевод одного файла UMREC1 в UMREC2: те же записи, то же начало. */
        const QString converted = dir.filePath(QStringLiteral("converted.umrec"));
        QVector<CapturePart> one;

        QVERIFY2(planCaptureFiles({a}, &one, &error), qPrintable(error));
        QVERIFY2(writeMergedCapture(one, converted, &error, RecordCodec::Zlib), qPrintable(error));

        const QVector<Datagram> before = readAll(a);
        const QVector<Datagram> after = readAll(converted);

        QCOMPARE(after.size(), before.size());

        for (int i = 0; i < before.size(); i++) {
            QVERIFY(same(after[i], before[i]));
        }

        RecordHeader header;

        QVERIFY(RecordReader::readHeader(converted, &header));
        QCOMPARE(header.version, 2);
        QCOMPARE(header.startWallMs, kWall);
        QCOMPARE(header.startMonoUs, 5 * kSec);
    }
};

QTEST_GUILESS_MAIN(TestRecorder)
#include "tst_recorder.moc"
