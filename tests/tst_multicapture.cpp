/*
 * Захват из нескольких последовательных файлов: общая ось, схемы и часы
 * устройств через границу файлов, перекрытие и повтор, оборванный файл в
 * середине, метки по файлам частей, сохранение одним файлом и сведения для
 * агента. Файлы собираются через Recorder с заданным началом записи, поэтому
 * время каждой датаграммы известно точно.
 */

#include "testcapture.h"

#include "unimon/agent/query.h"
#include "unimon/engine/engine.h"

#include <QFileInfo>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

using namespace um;
using namespace testcapture;

namespace {

/* Отсчёты сигнала: время ПК, время устройства и значение. */
struct Samples {
    QVector<TimeUs> pc;
    QVector<TimeUs> dev;
    QVector<qint64> values;

    bool operator==(const Samples &other) const { return pc == other.pc && dev == other.dev && values == other.values; }
};

Samples samples(const Registry &registry, const QString &path)
{
    Samples out;
    const int id = registry.findSignal(path);

    if (id < 0) {
        return out;
    }

    const SignalSeries &series = registry.signal(id).series;

    for (int i = 0; i < series.size(); i++) {
        out.pc.append(series.pcAt(i));
        out.dev.append(series.devAt(i));
        out.values.append(series.valueAt(i));
    }

    return out;
}

const DeviceInfo *device(const Registry &registry, const QString &name)
{
    for (int id = 0; id < registry.deviceCount(); id++) {
        if (registry.device(id).name == name) {
            return &registry.device(id);
        }
    }

    return nullptr;
}

/* Метка в файле меток части. */
Mark mark(const int id, const TimeUs start, const QString &text, const MarkAuthor author = MarkAuthor::User)
{
    Mark m;

    m.id = id;
    m.start = start;
    m.end = start;
    m.text = text;
    m.author = author;

    return m;
}

bool writeMarks(const QString &capture, const QVector<Mark> &marks, const QString &note, const int nextId)
{
    MarkStore store;

    store.assign(marks, note, nextId);

    return store.save(MarkStore::markFileFor(capture));
}

QByteArray readAll(const QString &path)
{
    QFile file(path);

    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

/*
 * Нарезка одного захвата двумя файлами одного процесса: a - [0, 10 с) оси, b -
 * [10 с, 20 с). Схема устройства есть только в a; в начале b - схема так, как её
 * ставит запись (knownSchemaSource). Время устройства идёт непрерывно (1 с в
 * начале a).
 */
void writeRotation(const QString &a, const QString &b)
{
    Stream stream;
    QVector<Datagram> first = stream.schema(5 * kSec, kSec);

    first += stream.data(5 * kSec, 15 * kSec, kSec);
    QVERIFY(writeCapture(a, 5 * kSec, kWall, first));

    QVector<Datagram> second = stream.schema(15 * kSec, 11 * kSec, true);

    second += stream.data(15 * kSec, 25 * kSec, 11 * kSec);
    QVERIFY(writeCapture(b, 15 * kSec, kWall + 10002, second)); // календарь на стыке - с неточностью в 2 мс
}

} // namespace

class TestMultiCapture : public QObject
{
    Q_OBJECT

private slots:
    void rotationFilesJoinExactly()
    {
        QTemporaryDir dir;
        const QString a = dir.filePath(QStringLiteral("a.umrec"));
        const QString b = dir.filePath(QStringLiteral("b.umrec"));
        Engine engine;
        QString error;

        writeRotation(a, b);

        QVERIFY2(engine.openCaptures({b, a}, &error), qPrintable(error));
        QVERIFY(engine.captureState() == Engine::CaptureState::File);
        QCOMPARE(engine.captureFile(), a);
        QCOMPARE(engine.captureFiles(), QStringList({a, b}));
        QCOMPARE(engine.captureParts()[1].offsetUs, 10 * kSec);
        QCOMPARE(engine.captureStartWallMs(), kWall);
        QVERIFY2(engine.captureNote().isEmpty(), qPrintable(engine.captureNote()));

        /* Сигнал непрерывен: 200 отсчётов ровно через 100 мс, b разобран по схеме из a. */
        const Registry &registry = *engine.registry();
        const Samples adc = samples(registry, kAdc);

        QCOMPARE(adc.values.size(), 200);

        for (int i = 0; i < adc.values.size(); i++) {
            QCOMPARE(adc.pc[i], i * kStep);
            QCOMPARE(adc.values[i], qint64(i));
        }

        QCOMPARE(registry.now(), 19 * kSec + 9 * kStep);

        /* Ни перезапуска, ни разрыва приёма на стыке; схема из начала b - не сообщение устройства. */
        const DeviceInfo *d = device(registry, kDevice);

        QVERIFY(d);
        QCOMPARE(d->clock.restarts(), quint32(0));
        QCOMPARE(d->clock.segments().size(), 1);
        QCOMPARE(d->stats.lostPackets, quint64(0));
    }

    void unrelatedClocksUseWallTime()
    {
        QTemporaryDir dir;
        const QString a = dir.filePath(QStringLiteral("a.umrec"));
        const QString b = dir.filePath(QStringLiteral("b.umrec"));
        Stream stream;
        Engine engine;
        QString error;

        /* b писал другой процесс: его монотонные часы ушли далеко, календарь - через 10 с после a. */
        QVERIFY(writeCapture(a, 5 * kSec, kWall, stream.schema(5 * kSec, kSec) + stream.data(5 * kSec, 15 * kSec, kSec)));
        QVERIFY(writeCapture(b, 7000 * kSec, kWall + 10000, stream.data(7000 * kSec, 7010 * kSec, 11 * kSec)));

        QVERIFY2(engine.openCaptures({a, b}, &error), qPrintable(error));
        QCOMPARE(engine.captureParts()[1].offsetUs, 10 * kSec);

        const Samples adc = samples(*engine.registry(), kAdc);

        QCOMPARE(adc.values.size(), 200);
        QCOMPARE(adc.pc[100], 10 * kSec);
        QCOMPARE(adc.pc[199], 19 * kSec + 9 * kStep);
        QCOMPARE(device(*engine.registry(), kDevice)->clock.restarts(), quint32(0));
    }

    void gapBetweenFiles()
    {
        QTemporaryDir dir;
        const QString a = dir.filePath(QStringLiteral("a.umrec"));
        const QString b = dir.filePath(QStringLiteral("b.umrec"));
        const QString c = dir.filePath(QStringLiteral("c.umrec"));
        Stream stream;
        Engine engine;
        QString error;

        /* Между a и b - 20 с без записи; устройство всё это время работало. */
        QVERIFY(writeCapture(a, 5 * kSec, kWall, stream.schema(5 * kSec, kSec) + stream.data(5 * kSec, 15 * kSec, kSec)));
        QVERIFY(writeCapture(b, 35 * kSec, kWall + 30000, stream.data(35 * kSec, 45 * kSec, 31 * kSec)));

        QVERIFY2(engine.openCaptures({a, b}, &error), qPrintable(error));

        const DeviceInfo *d = device(*engine.registry(), kDevice);

        QCOMPARE(engine.registry()->now(), 39 * kSec + 9 * kStep);
        QCOMPARE(samples(*engine.registry(), kAdc).pc[100], 30 * kSec);
        QCOMPARE(d->clock.restarts(), quint32(0));
        QCOMPARE(d->clock.segments().size(), 2); // разрыв приёма, а не перезапуск
        QCOMPARE(d->clock.segments()[1].startPc, 30 * kSec);

        /* А если устройство в промежутке перезапустилось (время пошло с нуля) - это видно. */
        Stream restarted;

        QVERIFY(writeCapture(c, 35 * kSec, kWall + 30000, restarted.data(35 * kSec, 45 * kSec, kSec / 2)));
        QVERIFY2(engine.openCaptures({a, c}, &error), qPrintable(error));
        QCOMPARE(device(*engine.registry(), kDevice)->clock.restarts(), quint32(1));
        QCOMPARE(device(*engine.registry(), kDevice)->clock.segments()[1].startPc, 30 * kSec);
    }

    void badSetsAreRefused()
    {
        QTemporaryDir dir;
        const QString a = dir.filePath(QStringLiteral("a.umrec"));
        const QString b = dir.filePath(QStringLiteral("b.umrec"));
        const QString overlap = dir.filePath(QStringLiteral("overlap.umrec"));
        Stream stream;
        Engine engine;
        QString error;

        writeRotation(a, b);
        QVERIFY(writeCapture(overlap, 9 * kSec, kWall + 4000, stream.data(9 * kSec, 12 * kSec, 5 * kSec)));

        QVERIFY2(engine.openCapture(a, &error), qPrintable(error));

        /* Перекрытие: файлы не последовательные. Открытый захват остаётся как был. */
        QVERIFY(!engine.openCaptures({a, overlap}, &error));
        QVERIFY2(error.contains(QStringLiteral("файлы перекрываются по времени")) && error.contains(QStringLiteral("a.umrec"))
                     && error.contains(QStringLiteral("overlap.umrec")),
                 qPrintable(error));
        QCOMPARE(engine.captureFiles(), QStringList({a}));
        QCOMPARE(samples(*engine.registry(), kAdc).values.size(), 100);

        QVERIFY(!engine.openCaptures({a, b, a}, &error));
        QVERIFY2(error.contains(QStringLiteral("дважды")), qPrintable(error));
        QCOMPARE(engine.captureFiles(), QStringList({a}));
    }

    void damagedFileInTheMiddle()
    {
        QTemporaryDir dir;
        const QString a = dir.filePath(QStringLiteral("a.umrec"));
        const QString b = dir.filePath(QStringLiteral("b.umrec"));
        const QString c = dir.filePath(QStringLiteral("c.umrec"));
        Stream stream;
        Engine engine;
        QString error;

        QVERIFY(writeCapture(a, 5 * kSec, kWall, stream.schema(5 * kSec, kSec) + stream.data(5 * kSec, 15 * kSec, kSec)));
        QVERIFY(writeCapture(b, 15 * kSec, kWall + 10000, stream.data(15 * kSec, 25 * kSec, 11 * kSec)));
        QVERIFY(writeCapture(c, 25 * kSec, kWall + 20000, stream.data(25 * kSec, 35 * kSec, 21 * kSec)));

        /* Хвост b оборван посреди последнего блока (блок - секунда данных): этот блок не читается. */
        qint64 cutAt = 0;

        {
            RecordReader reader;

            QVERIFY(reader.open(b));
            QCOMPARE(reader.blocks().size(), 10);
            cutAt = reader.blocks().last().offset + 20;
        }

        QFile file(b);

        QVERIFY(file.resize(cutAt));

        QVERIFY2(engine.openCaptures({a, b, c}, &error), qPrintable(error));
        QVERIFY2(engine.captureNote().contains(QStringLiteral("файл b.umrec оборван")), qPrintable(engine.captureNote()));
        QVERIFY(engine.captureNote().contains(QStringLiteral("90 датаграмм")));
        QVERIFY(engine.captureParts()[1].damaged);
        QVERIFY(!engine.captureParts()[2].damaged);

        /* Дальше прочитан следующий файл. */
        const Samples adc = samples(*engine.registry(), kAdc);

        QCOMPARE(adc.values.size(), 290);
        QCOMPARE(adc.values.last(), qint64(299));
        QCOMPARE(adc.pc.last(), 29 * kSec + 9 * kStep);
    }

    void marksOfAllParts()
    {
        QTemporaryDir dir;
        const QString a = dir.filePath(QStringLiteral("a.umrec"));
        const QString b = dir.filePath(QStringLiteral("b.umrec"));
        Stream stream;
        Engine engine;
        QString error;

        /* a - [0, 10 с) оси, b - с 12 с: между ними 2 с без записи. */
        QVERIFY(writeCapture(a, 5 * kSec, kWall, stream.schema(5 * kSec, kSec) + stream.data(5 * kSec, 15 * kSec, kSec)));
        QVERIFY(writeCapture(b, 17 * kSec, kWall + 12000, stream.data(17 * kSec, 27 * kSec, 13 * kSec)));

        Mark interval = mark(4, 2 * kSec, QStringLiteral("a-интервал"), MarkAuthor::Host);

        interval.interval = true;
        interval.end = 3 * kSec;

        QVERIFY(writeMarks(a, {mark(1, kSec, QStringLiteral("a1")), interval}, QStringLiteral("стенд 2"), 5));
        QVERIFY(writeMarks(b, {mark(1, 2 * kSec, QStringLiteral("b1"))}, QStringLiteral("прошивка 1.2"), 2));

        QVERIFY2(engine.openCaptures({a, b}, &error), qPrintable(error));

        /* Метки обоих файлов - на общей оси, с номерами без повторов. */
        const QVector<Mark> marks = engine.marks()->marks();

        QCOMPARE(marks.size(), 3);
        QCOMPARE(marks[0].text, QStringLiteral("a1"));
        QCOMPARE(marks[0].start, kSec);
        QCOMPARE(marks[1].text, QStringLiteral("a-интервал"));
        QCOMPARE(marks[1].end, 3 * kSec);
        QVERIFY(marks[1].author == MarkAuthor::Host);
        QCOMPARE(marks[2].text, QStringLiteral("b1"));
        QCOMPARE(marks[2].start, 14 * kSec);
        QCOMPARE(QSet<int>({marks[0].id, marks[1].id, marks[2].id}).size(), 3);
        QCOMPARE(engine.marks()->note(), QStringLiteral("a.umrec: стенд 2\nb.umrec: прошивка 1.2"));
        QCOMPARE(engine.marksFile(), MarkStore::markFileFor(a));

        const QByteArray aBefore = readAll(MarkStore::markFileFor(a));
        MarkStore check;

        /* Новая метка в b - в файл меток b со своим номером; файл a не переписывается. */
        Mark added = mark(0, 15 * kSec, QStringLiteral("новая"));
        const int addedId = engine.marks()->add(added);

        QVERIFY(check.load(MarkStore::markFileFor(b)));
        QCOMPARE(check.marks().size(), 2);
        QCOMPARE(check.marks()[1].text, QStringLiteral("новая"));
        QCOMPARE(check.marks()[1].start, 3 * kSec);
        QCOMPARE(check.marks()[1].id, 2);
        QCOMPARE(readAll(MarkStore::markFileFor(a)), aBefore);

        /* Метка в промежутке между файлами - в предыдущий файл. */
        engine.marks()->add(mark(0, 11 * kSec, QStringLiteral("в промежутке")));
        QVERIFY(check.load(MarkStore::markFileFor(a)));
        QCOMPARE(check.marks().size(), 3);
        QCOMPARE(check.marks().last().start, 11 * kSec);
        QCOMPARE(check.marks().last().id, 5);

        /* Правка метки из a оставляет ей прежний номер в файле a. */
        Mark a1 = marks[0];

        a1.text = QStringLiteral("a1 поправлена");
        QVERIFY(engine.marks()->update(a1));
        QVERIFY(check.load(MarkStore::markFileFor(a)));
        QCOMPARE(check.find(1)->text, QStringLiteral("a1 поправлена"));

        /* Метка, перенесённая в b, уходит из a и получает номер в b. */
        a1.start = a1.end = 13 * kSec;
        QVERIFY(engine.marks()->update(a1));
        QVERIFY(check.load(MarkStore::markFileFor(a)));
        QVERIFY(!check.find(1));
        QVERIFY(check.load(MarkStore::markFileFor(b)));
        QCOMPARE(check.marks().size(), 3);
        QCOMPARE(check.find(3)->text, QStringLiteral("a1 поправлена"));
        QCOMPARE(check.find(3)->start, kSec);

        /* Описание при правке целиком уходит в первый файл, у второго стирается. */
        engine.marks()->setNote(QStringLiteral("общее описание"));
        QVERIFY(check.load(MarkStore::markFileFor(a)));
        QCOMPARE(check.note(), QStringLiteral("общее описание"));
        QVERIFY(check.load(MarkStore::markFileFor(b)));
        QVERIFY(check.note().isEmpty());

        /* Без меток и описания у b не остаётся файла меток. */
        engine.marks()->remove(addedId);
        engine.marks()->remove(marks[2].id);
        engine.marks()->remove(a1.id);
        QVERIFY(!QFileInfo::exists(MarkStore::markFileFor(b)));

        /* Другой экземпляр видит то же самое. */
        Engine reader;

        QVERIFY2(reader.openCaptures({a, b}, &error), qPrintable(error));
        QCOMPARE(reader.marks()->marks().size(), engine.marks()->marks().size());
        QCOMPARE(reader.marks()->note(), QStringLiteral("общее описание"));
    }

    void savedAsOneFile()
    {
        QTemporaryDir dir;
        const QString a = dir.filePath(QStringLiteral("a.umrec"));
        const QString b = dir.filePath(QStringLiteral("b.umrec"));
        const QString c = dir.filePath(QStringLiteral("c.umrec"));
        const QString merged = dir.filePath(QStringLiteral("merged.umrec"));
        Stream stream;
        Engine engine;
        QString error;

        /* Нарезка, затем промежуток и файл другого процесса с перезапуском устройства. */
        writeRotation(a, b);

        Stream other;

        QVERIFY(writeCapture(c, 3 * kSec, kWall + 30000, other.data(3 * kSec, 8 * kSec, kSec / 2)));
        QVERIFY(writeMarks(a, {mark(1, kSec, QStringLiteral("a1"))}, QStringLiteral("стенд 2"), 2));
        QVERIFY(writeMarks(c, {mark(1, 2 * kSec, QStringLiteral("c1"))}, QString(), 2));

        QVERIFY2(engine.openCaptures({a, b, c}, &error), qPrintable(error));
        QVERIFY(!engine.hasUnsavedCapture());

        const Samples state = samples(*engine.registry(), kState);
        const Samples adc = samples(*engine.registry(), kAdc);
        const QVector<ClockSegment> segments = device(*engine.registry(), kDevice)->clock.segments();
        const TimeUs duration = engine.registry()->now();
        const QVector<Mark> marks = engine.marks()->marks();

        QCOMPARE(adc.values.size(), 250);
        QCOMPARE(segments.size(), 2);
        QCOMPARE(device(*engine.registry(), kDevice)->clock.restarts(), quint32(1));

        QVERIFY2(engine.saveCapture(merged, &error), qPrintable(error));

        /* Дальше это захват из одного сохранённого файла. */
        QCOMPARE(engine.captureFiles(), QStringList({merged}));
        QCOMPARE(engine.captureFile(), merged);
        QCOMPARE(engine.marksFile(), MarkStore::markFileFor(merged));
        QVERIFY(engine.captureNote().isEmpty());

        /* Открытый из него захват - тот же: сигналы, отсчёты, время, часы устройства, метки. */
        Engine reader;

        QVERIFY2(reader.openCapture(merged, &error), qPrintable(error));
        QCOMPARE(reader.captureParts().size(), 1);
        QCOMPARE(reader.captureStartWallMs(), kWall);
        QCOMPARE(reader.registry()->now(), duration);
        QCOMPARE(reader.registry()->signalCount(), engine.registry()->signalCount());
        QVERIFY(samples(*reader.registry(), kState) == state);
        QVERIFY(samples(*reader.registry(), kAdc) == adc);

        const QVector<ClockSegment> readSegments = device(*reader.registry(), kDevice)->clock.segments();

        QCOMPARE(readSegments.size(), segments.size());

        for (int i = 0; i < segments.size(); i++) {
            QCOMPARE(readSegments[i].startPc, segments[i].startPc);
            QCOMPARE(readSegments[i].endPc, segments[i].endPc);
            QCOMPARE(readSegments[i].epoch, segments[i].epoch);
        }

        QCOMPARE(reader.marks()->marks().size(), 2);
        QCOMPARE(reader.marks()->marks()[1].start, marks[1].start);
        QCOMPARE(reader.marks()->marks()[1].text, QStringLiteral("c1"));
        QCOMPARE(reader.marks()->note(), QStringLiteral("стенд 2"));

        /* Новая метка идёт в файл меток сохранённого захвата, части не трогаются. */
        engine.marks()->add(mark(0, 5 * kSec, QStringLiteral("после сохранения")));

        MarkStore check;

        QVERIFY(check.load(MarkStore::markFileFor(merged)));
        QCOMPARE(check.marks().size(), 3);
        QVERIFY(check.load(MarkStore::markFileFor(a)));
        QCOMPARE(check.marks().size(), 1);
    }

    void agentSeesAllFiles()
    {
        QTemporaryDir dir;
        const QString a = dir.filePath(QStringLiteral("a.umrec"));
        const QString b = dir.filePath(QStringLiteral("b.umrec"));
        Engine engine;
        QString error;

        writeRotation(a, b);
        QVERIFY2(engine.openCaptures({a, b}, &error), qPrintable(error));

        /* Так сведения о файлах передают окно и unimon_mcp. */
        CaptureQuery query(engine.registry(), engine.marks());
        QVector<CaptureQuery::File> files;

        for (const CapturePart &part : engine.captureParts()) {
            files.append({part.path, part.offsetUs, part.endUs(), part.damaged});
        }

        query.setFiles(files);

        const QJsonObject info = query.call(QStringLiteral("capture_info"), QJsonObject(), &error);

        QVERIFY2(error.isEmpty(), qPrintable(error));

        const QJsonArray list = info.value(QStringLiteral("files")).toArray();

        QCOMPARE(list.size(), 2);
        QCOMPARE(list[0].toObject().value(QStringLiteral("path")).toString(), a);
        QCOMPARE(list[1].toObject().value(QStringLiteral("path")).toString(), b);
        QCOMPARE(list[1].toObject().value(QStringLiteral("start_us")).toVariant().toLongLong(), 10 * kSec);
        QCOMPARE(list[1].toObject().value(QStringLiteral("end_us")).toVariant().toLongLong(), 19 * kSec + 9 * kStep);
        QVERIFY(!list[1].toObject().value(QStringLiteral("damaged")).toBool());
    }
};

QTEST_GUILESS_MAIN(TestMultiCapture)
#include "tst_multicapture.moc"
