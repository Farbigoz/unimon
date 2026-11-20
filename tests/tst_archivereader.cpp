/*
 * Чтение архива по участкам (archivereader): подробные участки, сводка за любой
 * период, весь период по индексам, фоновая загрузка с отменой; Player по
 * участкам; инструменты агента для большого архива.
 *
 * Главная проверка - равенство разбору всего архива с начала (loadCaptureParts)
 * на архиве из tst_partindex (testarchive.h): перезапуски, перепрошивка со сменой
 * вида сигнала, сборка схемы и придержанные сообщения на стыке частей, строки,
 * промежуток, части разных процессов, оборванная последняя часть; ещё и с
 * сообщениями одного устройства, легшими в файл с опозданием (соседние блоки
 * перекрываются по времени). Для множества участков, в том числе через стыки
 * частей и промежуток, отсчёты участка на [from, to) и значение на from те же,
 * что у полного разбора. Сводка - против подсчёта по полному разбору.
 */

#include "testarchive.h"

#include "unimon/agent/query.h"
#include "unimon/engine/engine.h"
#include "unimon/engine/player.h"
#include "unimon/io/archivereader.h"

#include <QJsonArray>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <algorithm>
#include <atomic>
#include <functional>
#include <map>

using namespace um;
using namespace testarchive;

namespace {

const QString kAdc5 = QStringLiteral("5A/CH/ADC"); // меняет вид при перепрошивке: полный разбор стирает его историю

class FnThread : public QThread
{
public:
    explicit FnThread(std::function<void()> fn) : m_fn(std::move(fn)) {}

protected:
    void run() override { m_fn(); }

private:
    std::function<void()> m_fn;
};

ArchiveOptions readerOptions(const bool build = true)
{
    ArchiveOptions o;

    o.index = testOptions();
    o.overviewBuckets = 10; // 250 с архива - интервалы в памяти по 25 с: запросы идут и из памяти, и из индексов
    o.buildIndexes = build;

    return o;
}

/* Отсчёты сигнала: последний раньше from и все на [from, to). */
struct Slice {
    int before = -1;
    QVector<int> inside;
};

Slice slice(const SignalSeries &s, const TimeUs from, const TimeUs to)
{
    Slice out;

    for (int k = 0; k < s.size(); k++) {
        if (s.pcAt(k) < from) {
            out.before = k;
        } else if (s.pcAt(k) < to) {
            out.inside.append(k);
        }
    }

    return out;
}

bool sameSample(const SignalSeries &a, const int i, const SignalSeries &b, const int j)
{
    return a.pcAt(i) == b.pcAt(j) && a.devAt(i) == b.devAt(j) && a.valueAt(i) == b.valueAt(j);
}

/* Первое различие участка и полного разбора на [from, to); пусто - равны. */
QString compareWindow(const Registry &full, const Registry &got, const TimeUs from, const TimeUs to)
{
    for (int i = 0; i < full.signalCount(); i++) {
        const SignalInfo &a = full.signal(i);
        const int id = got.findSignal(a.path);
        const Slice x = slice(a.series, from, to);

        if (id < 0) {
            if (x.before >= 0 || !x.inside.isEmpty()) {
                return QStringLiteral("%1: сигнала нет в участке").arg(a.path);
            }

            continue;
        }

        const SignalInfo &b = got.signal(id);

        /* Смена вида стирает историю: полный разбор не помнит прежних отсчётов. */
        if (a.kind != b.kind) {
            continue;
        }

        const Slice y = slice(b.series, from, to);

        if ((x.before < 0) != (y.before < 0) || (x.before >= 0 && !sameSample(a.series, x.before, b.series, y.before))) {
            return QStringLiteral("%1: значение на начале участка").arg(a.path);
        }

        if (x.inside.size() != y.inside.size()) {
            return QStringLiteral("%1: отсчётов %2 и %3").arg(a.path).arg(x.inside.size()).arg(y.inside.size());
        }

        for (int k = 0; k < x.inside.size(); k++) {
            if (!sameSample(a.series, x.inside[k], b.series, y.inside[k])) {
                return QStringLiteral("%1: отсчёт %2 (%3 мкс)").arg(a.path).arg(k).arg(a.series.pcAt(x.inside[k]));
            }
        }

        if (a.texts && b.texts) {
            for (const int k : x.inside) {
                if (a.texts->at(a.series.valueAt(k)) != b.texts->at(a.series.valueAt(k))) {
                    return QStringLiteral("%1: строка").arg(a.path);
                }
            }
        }
    }

    return QString();
}

/* Участки: начала через 3,7 с от -3 с до конца, длины от полсекунды до 70 с. */
QVector<QPair<TimeUs, TimeUs>> windowList()
{
    QVector<QPair<TimeUs, TimeUs>> out;

    for (TimeUs from = -3 * kSec; from < 255 * kSec; from += 3700 * kMs) {
        for (const TimeUs length : {500 * kMs, 4 * kSec, 20 * kSec, 70 * kSec}) {
            out.append({from, from + length});
        }
    }

    /* Ровно на стыках частей и на границе промежутка. */
    for (const TimeUs t : {60 * kSec, 118 * kSec, 150 * kSec, 210 * kSec}) {
        out.append({t, t + 2 * kSec});
        out.append({t - 2 * kSec, t});
        out.append({t - 1, t + 1});
    }

    return out;
}

/* Вклад в сводку по полному разбору: интервал индекса части с сменами или значение на начало части. */
struct Contrib {
    TimeUs mid = 0;
    qint64 key = 0;
    quint32 changes = 0;
    bool hasRange = false;
    qint64 min = 0;
    qint64 max = 0;
    bool hasLast = false;
    qint64 last = 0;
    DeviceBucket counts;
};

qint64 orderKey(const int part, const qint64 bucket)
{
    return (qint64(part) << 32) + bucket + (qint64(1) << 31);
}

/* Разбор с начала по частям тем же путём, что строитель индекса: что добавила каждая часть по интервалам. */
bool bruteForce(const QVector<CapturePart> &parts, const TimeUs bucket, Registry *full,
                QHash<QString, QVector<Contrib>> *sigs, QHash<QString, QVector<Contrib>> *devs)
{
    Ingest ingest(full);
    const TimeUs base = parts.first().startMonoUs;

    full->reset();
    ingest.reset(false);
    ingest.setOrigin(base);

    for (int k = 0; k < parts.size(); k++) {
        const CapturePart &part = parts[k];
        QHash<QString, quint64> storedBefore;
        QHash<QString, QPair<bool, qint64>> valueBefore;

        for (int i = 0; i < full->signalCount(); i++) {
            const SignalSeries &s = full->signal(i).series;

            storedBefore.insert(full->signal(i).path, s.stored());
            valueBefore.insert(full->signal(i).path, {!s.isEmpty(), s.isEmpty() ? 0 : s.lastValue()});
        }

        RecordReader reader;
        QVector<Datagram> block;

        if (!reader.open(part.path)) {
            return false;
        }

        for (int b = 0; b < reader.blocks().size() && reader.readBlock(b, &block); b++) {
            for (int a = 0; a < block.size();) {
                const qint64 n = floorDiv(block[a].pcUs - part.startMonoUs, bucket);
                int e = a + 1;

                while (e < block.size() && floorDiv(block[e].pcUs - part.startMonoUs, bucket) == n) {
                    e++;
                }

                QVector<Datagram> run = block.mid(a, e - a);
                QHash<QString, DeviceStats> statsBefore;

                for (int i = 0; i < full->deviceCount(); i++) {
                    statsBefore.insert(full->device(i).name, full->device(i).stats);
                }

                for (Datagram &d : run) {
                    d.pcUs = partTimeOnAxis(part, base, d.pcUs);
                }

                ingest.onDatagrams(run);

                for (int i = 0; i < full->deviceCount(); i++) {
                    const DeviceStats now = full->device(i).stats;
                    const DeviceStats before = statsBefore.value(full->device(i).name);

                    if (now != before) {
                        Contrib c;

                        c.mid = part.offsetUs + n * bucket + bucket / 2;
                        c.counts.packets = now.packets - before.packets;
                        c.counts.lostPackets = now.lostPackets - before.lostPackets;
                        c.counts.duplicates = now.duplicates - before.duplicates;
                        c.counts.undecoded = now.undecoded - before.undecoded;
                        (*devs)[full->device(i).name].append(c);
                    }
                }

                a = e;
            }
        }

        for (int i = 0; i < full->signalCount(); i++) {
            const SignalInfo &s = full->signal(i);

            if (s.path == kAdc5) {
                continue;
            }

            const QPair<bool, qint64> before = valueBefore.value(s.path, {false, 0});

            if (before.first) {
                Contrib c;

                c.mid = part.offsetUs;
                c.key = qint64(k) << 32;
                c.hasLast = true;
                c.last = before.second;
                (*sigs)[s.path].append(c);
            }

            const int fresh = static_cast<int>(s.series.stored() - storedBefore.value(s.path, 0));
            std::map<qint64, Contrib> byBucket;

            for (int n = s.series.size() - fresh; n < s.series.size(); n++) {
                const qint64 b = floorDiv(s.series.pcAt(n) - part.offsetUs, bucket);
                Contrib &c = byBucket[b];
                const qint64 v = s.series.valueAt(n);

                c.min = (c.changes == 0) ? v : qMin(c.min, v);
                c.max = (c.changes == 0) ? v : qMax(c.max, v);
                c.last = v;
                c.changes++;
            }

            for (auto &e : byBucket) {
                e.second.mid = part.offsetUs + e.first * bucket + bucket / 2;
                e.second.key = orderKey(k, e.first);
                e.second.hasLast = true;
                e.second.hasRange = s.kind != ValueKind::Text;
                (*sigs)[s.path].append(e.second);
            }
        }
    }

    return true;
}

struct Expected {
    quint32 changes = 0;
    bool hasRange = false;
    qint64 min = 0;
    qint64 max = 0;
    bool known = false;
    qint64 last = 0;
};

/* Ожидаемая сводка сигнала по правилам ArchiveReader::signalSummary. */
QVector<Expected> expectedSummary(const QVector<Contrib> &list, const TimeUs from, const TimeUs to, const TimeUs r)
{
    const qint64 k0 = floorDiv(from, r);
    const qint64 k1 = -floorDiv(-to, r);
    QVector<Expected> out(static_cast<int>(k1 - k0));
    QVector<qint64> bestKey(out.size(), std::numeric_limits<qint64>::min());
    qint64 carryKey = std::numeric_limits<qint64>::min();
    bool carryKnown = false;
    qint64 carry = 0;

    for (const Contrib &c : list) {
        const qint64 k = floorDiv(c.mid, r);

        if (k < k0) {
            if (c.key > carryKey) {
                carryKey = c.key;
                carry = c.last;
                carryKnown = true;
            }

            continue;
        }

        if (k >= k1) {
            continue;
        }

        Expected &e = out[static_cast<int>(k - k0)];

        e.changes += c.changes;

        if (c.hasRange && c.changes > 0) {
            e.min = e.hasRange ? qMin(e.min, c.min) : c.min;
            e.max = e.hasRange ? qMax(e.max, c.max) : c.max;
            e.hasRange = true;
        }

        if (c.key > bestKey[static_cast<int>(k - k0)]) {
            bestKey[static_cast<int>(k - k0)] = c.key;
            e.last = c.last; // временно: последнее значение интервала
            e.known = true;
        }
    }

    for (int i = 0; i < out.size(); i++) {
        if (out[i].known && bestKey[i] > carryKey) {
            carryKey = bestKey[i];
            carry = out[i].last;
            carryKnown = true;
        }

        out[i].known = carryKnown;
        out[i].last = carry;
    }

    return out;
}

/*
 * Состояние двух Player на одной позиции: значения сигналов и устройства; пусто -
 * одно и то же. full - сравнивать у устройств и последний приём и число
 * перезапусков: StateView обновляет их только вместе с событиями устройств
 * (связь, перезапуск), поэтому у воспроизводящего и переходящего Player они
 * отстают по-разному.
 */
QString compareState(const Player &whole, const Player &parts, const bool full = true)
{
    if (whole.signalPaths() != parts.signalPaths() || whole.devices() != parts.devices()) {
        return QStringLiteral("сигналы или устройства");
    }

    for (const QString &path : whole.signalPaths()) {
        if (path == kAdc5) {
            continue;
        }

        const Value a = whole.value(path);
        const Value b = parts.value(path);

        if (a.valid != b.valid || (a.valid && (a.raw != b.raw || a.text != b.text || a.timeUs != b.timeUs))) {
            return QStringLiteral("%1: %2 и %3").arg(path, a.valid ? a.text : QStringLiteral("-"), b.valid ? b.text : QStringLiteral("-"));
        }
    }

    for (const QString &name : whole.devices()) {
        const DeviceState a = whole.device(name);
        const DeviceState b = parts.device(name);

        if (a.link != b.link || (full && (a.restarts != b.restarts || a.lastSeenUs != b.lastSeenUs)) || a.packets != b.packets
            || a.lostPackets != b.lostPackets) {
            return QStringLiteral("устройство %1: связь %2/%3, перезапуски %4/%5, приём %6/%7, пакеты %8/%9")
                .arg(name)
                .arg(int(a.link))
                .arg(int(b.link))
                .arg(a.restarts)
                .arg(b.restarts)
                .arg(a.lastSeenUs)
                .arg(b.lastSeenUs)
                .arg(a.packets)
                .arg(b.packets);
        }
    }

    return QString();
}

QString historyText(const QVector<Value> &list)
{
    QStringList out;

    for (const Value &v : list) {
        out.append(QStringLiteral("%1=%2").arg(v.timeUs).arg(v.text));
    }

    return out.join(QLatin1Char(' '));
}

/* Вызов инструмента агента: результат или текст ошибки. */
QJsonObject callTool(CaptureQuery &query, const QString &tool, const QJsonObject &args, QString *error)
{
    error->clear();

    return query.call(tool, args, error);
}

} // namespace

class TestArchiveReader : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { registerDatagramTypes(); }

    /* Участки - то же, что полный разбор, на [from, to) и на from. */
    void windowsMatchFullDecode_data()
    {
        QTest::addColumn<qint64>("lateUs");

        QTest::newRow("по порядку") << qint64(0);
        QTest::newRow("7A с опозданием 0,6 с") << qint64(600 * kMs);
    }

    void windowsMatchFullDecode()
    {
        QFETCH(qint64, lateUs);

        QTemporaryDir dir;
        const QStringList paths = writeArchive(QDir(dir.path()), lateUs);
        Registry full;
        Ingest fullIngest(&full);
        ArchiveReader reader;
        QString error;

        QVERIFY(!paths.isEmpty());
        QVERIFY2(loadCaptureFiles(paths, &full, &fullIngest, nullptr, &error), qPrintable(error));
        QVERIFY2(reader.open(paths, readerOptions(), IndexProgress(), &error), qPrintable(error));
        QCOMPARE(reader.parts().size(), 4);

        for (const ArchivePart &part : reader.parts()) {
            QVERIFY(part.indexed);
            QVERIFY(part.exact);
        }

        for (const auto &w : windowList()) {
            const std::unique_ptr<ArchiveWindow> window = reader.loadWindow(w.first, w.second, &error);
            const QString where = QStringLiteral("[%1, %2) мкс: ").arg(w.first).arg(w.second);

            QVERIFY2(window, qPrintable(where + error));
            QVERIFY2(window->exact() && window->note().isEmpty(), qPrintable(where + window->note()));
            QVERIFY(window->decodeStartUs() <= w.first - kWindowMarginUs || window->decodeStartUs() == 0);

            /* Лишнего - не больше периода контрольных точек (кроме начала в промежутке между частями). */
            const int part = reader.partAt(w.first - kWindowMarginUs);

            if (part >= 0 && w.first - kWindowMarginUs < reader.parts()[part].endUs()) {
                QVERIFY2(window->decodeStartUs() >= w.first - kWindowMarginUs - 2 * kSec, qPrintable(where));
            }
            QCOMPARE(window->fromUs(), w.first);
            QCOMPARE(window->toUs(), w.second);

            const QString diff = compareWindow(full, window->registry(), w.first, w.second);

            QVERIFY2(diff.isEmpty(), qPrintable(where + diff));
        }

        /* Продолжение участка (воспроизведение) - то же, что новый участок. */
        std::unique_ptr<ArchiveWindow> window = reader.loadWindow(40 * kSec, 45 * kSec, &error);

        QVERIFY(window);

        for (TimeUs to = 50 * kSec; to < 260 * kSec; to += 7 * kSec) {
            QVERIFY(reader.extendWindow(window.get(), to, to - 9 * kSec, &error));
            QCOMPARE(window->fromUs(), to - 9 * kSec);
            QCOMPARE(window->toUs(), to);

            const QString diff = compareWindow(full, window->registry(), to - 9 * kSec, to);

            QVERIFY2(diff.isEmpty(), qPrintable(QStringLiteral("до %1: ").arg(to) + diff));
        }

        QVERIFY(window->atEnd());
    }

    /* Части без индекса: UMREC1 посреди архива, ещё не проиндексированная последняя часть. */
    void partsWithoutIndex()
    {
        {
            QTemporaryDir dir;
            const QStringList paths = writeArchive(QDir(dir.path()), 0, 1);
            Registry full;
            Ingest fullIngest(&full);
            ArchiveReader reader;
            QString error;

            QVERIFY(!paths.isEmpty());
            QVERIFY(loadCaptureFiles(paths, &full, &fullIngest));
            QVERIFY2(reader.open(paths, readerOptions(), IndexProgress(), &error), qPrintable(error));
            QVERIFY(reader.parts()[0].indexed && reader.parts()[0].exact);
            QVERIFY(!reader.parts()[1].indexed);
            QVERIFY(reader.parts()[2].indexed && !reader.parts()[2].chained && !reader.parts()[2].exact);
            QVERIFY(reader.note().contains(QFileInfo(paths[1]).fileName()));

            /* Внутри первых двух частей - точно (вторая разбирается целиком с конца первой). */
            for (const auto &w : windowList()) {
                if (w.second > 118 * kSec) {
                    continue;
                }

                const std::unique_ptr<ArchiveWindow> window = reader.loadWindow(w.first, w.second, &error);

                QVERIFY(window);
                QVERIFY(window->exact());

                const QString diff = compareWindow(full, window->registry(), w.first, w.second);

                QVERIFY2(diff.isEmpty(), qPrintable(QStringLiteral("[%1, %2): ").arg(w.first).arg(w.second) + diff));
            }

            /* Дальше цепочка прервана: участок начат с нуля, это сказано. */
            const std::unique_ptr<ArchiveWindow> later = reader.loadWindow(170 * kSec, 180 * kSec, &error);

            QVERIFY(later);
            QVERIFY(!later->exact());
            QVERIFY(!later->note().isEmpty());
        }

        {
            /* Последняя часть ещё без индекса (пишется): участки в ней разбираются с конца третьей части. */
            QTemporaryDir dir;
            const QStringList paths = writeArchive(QDir(dir.path()));
            Registry full;
            Ingest fullIngest(&full);
            QVector<CapturePart> parts;
            QString error;

            QVERIFY(loadCaptureFiles(paths, &full, &fullIngest));
            QVERIFY(planCaptureFiles(paths, &parts));
            QVERIFY(ensurePartIndexes(parts, testOptions()));
            QVERIFY(QFile::remove(PartIndex::pathFor(paths[3])));

            ArchiveReader reader;

            QVERIFY2(reader.open(paths, readerOptions(false), IndexProgress(), &error), qPrintable(error));
            QVERIFY(!reader.parts()[3].indexed);

            for (const auto &w : windowList()) {
                if (w.first < 205 * kSec) {
                    continue;
                }

                const std::unique_ptr<ArchiveWindow> window = reader.loadWindow(w.first, w.second, &error);

                QVERIFY(window);
                QVERIFY(window->exact());
                QVERIFY(window->decodeStartUs() <= 210 * kSec);

                const QString diff = compareWindow(full, window->registry(), w.first, w.second);

                QVERIFY2(diff.isEmpty(), qPrintable(QStringLiteral("[%1, %2): ").arg(w.first).arg(w.second) + diff));
            }
        }
    }

    /* Сводка за разные периоды и с разным разрешением - против подсчёта по полному разбору. */
    void summariesMatchBruteForce()
    {
        QTemporaryDir dir;
        const QStringList paths = writeArchive(QDir(dir.path()), 600 * kMs);
        ArchiveReader reader;
        QVector<CapturePart> parts;
        Registry full;
        QHash<QString, QVector<Contrib>> sigs;
        QHash<QString, QVector<Contrib>> devs;
        QString error;
        const TimeUs bucket = testOptions().bucketUs;

        QVERIFY(!paths.isEmpty());
        QVERIFY2(reader.open(paths, readerOptions(), IndexProgress(), &error), qPrintable(error));
        QCOMPARE(reader.overviewBucketUs(), 25 * kSec);
        QVERIFY(planCaptureFiles(paths, &parts));
        QVERIFY(bruteForce(parts, bucket, &full, &sigs, &devs));

        int checked = 0;

        for (const TimeUs r : {5 * kSec, 10 * kSec, 15 * kSec, 25 * kSec, 35 * kSec, 50 * kSec, 100 * kSec, 300 * kSec}) {
            for (const TimeUs from : {-10 * kSec, 0 * kSec, 3 * kSec, 47 * kSec, 117 * kSec, 133 * kSec, 201 * kSec}) {
                for (const TimeUs length : {5 * kSec, 31 * kSec, 100 * kSec, 400 * kSec}) {
                    const TimeUs to = from + length;

                    for (int i = 0; i < full.signalCount(); i++) {
                        const SignalInfo &s = full.signal(i);

                        if (s.path == kAdc5) {
                            continue;
                        }

                        const int id = reader.findSignal(s.path);
                        const QVector<SignalSummary> got = reader.signalSummary(id, from, to, r);
                        const QVector<Expected> want = expectedSummary(sigs.value(s.path), from, to, r);
                        const QString where = QStringLiteral("%1, r %2 с, [%3, %4) с")
                                                  .arg(s.path)
                                                  .arg(r / kSec)
                                                  .arg(from / kSec)
                                                  .arg(to / kSec);

                        QVERIFY2(id >= 0, qPrintable(where));
                        QVERIFY2(got.size() == want.size(), qPrintable(where));

                        for (int k = 0; k < got.size(); k++) {
                            const SignalSummary &g = got[k];
                            const Expected &e = want[k];
                            const QString at = where + QStringLiteral(", интервал %1").arg(g.startUs / kSec);

                            QVERIFY2(g.startUs == (floorDiv(from, r) + k) * r && g.endUs == g.startUs + r, qPrintable(at));
                            QVERIFY2(g.changes == e.changes, qPrintable(at + QStringLiteral(": смены %1 и %2").arg(g.changes).arg(e.changes)));
                            QVERIFY2(g.hasRange == e.hasRange, qPrintable(at));
                            QVERIFY2(!g.hasRange || (g.min == e.min && g.max == e.max), qPrintable(at));
                            QVERIFY2(g.known == e.known, qPrintable(at + QStringLiteral(": известно")));
                            QVERIFY2(!g.known || g.last == e.last, qPrintable(at + QStringLiteral(": значение")));

                            if (s.kind == ValueKind::Text && g.known) {
                                QCOMPARE(g.lastText, s.texts->at(g.last));
                            }

                            checked++;
                        }

                        /* Итог периода - сумма интервалов. */
                        const SignalSummary total = ArchiveReader::merge(got);
                        quint32 changes = 0;

                        for (const Expected &e : want) {
                            changes += e.changes;
                        }

                        QCOMPARE(total.changes, changes);
                    }

                    for (int d = 0; d < full.deviceCount(); d++) {
                        const QString name = full.device(d).name;
                        const QVector<DeviceSummary> got = reader.deviceSummary(reader.findDevice(name), from, to, r);
                        const qint64 k0 = floorDiv(from, r);
                        QVector<DeviceBucket> want(got.size());

                        for (const Contrib &c : devs.value(name)) {
                            const qint64 k = floorDiv(c.mid, r) - k0;

                            if (k >= 0 && k < want.size()) {
                                want[static_cast<int>(k)].packets += c.counts.packets;
                                want[static_cast<int>(k)].lostPackets += c.counts.lostPackets;
                                want[static_cast<int>(k)].duplicates += c.counts.duplicates;
                                want[static_cast<int>(k)].undecoded += c.counts.undecoded;
                            }
                        }

                        for (int k = 0; k < got.size(); k++) {
                            QVERIFY2(got[k].packets == want[k].packets && got[k].lostPackets == want[k].lostPackets
                                         && got[k].duplicates == want[k].duplicates && got[k].undecoded == want[k].undecoded,
                                     qPrintable(QStringLiteral("%1, r %2, интервал %3").arg(name).arg(r).arg(got[k].startUs)));
                        }
                    }
                }
            }
        }

        QVERIFY(checked > 10000);

        /* Промежуток между частями (118..150 с) сводкой не покрыт, части - покрыты. */
        const QVector<SignalSummary> grid = reader.signalSummary(0, 0, 250 * kSec, 5 * kSec);

        QVERIFY(grid[2].covered);
        QVERIFY(!grid[27].covered);
        QVERIFY(grid[40].covered);
    }

    /* Весь период по индексам: части, промежуток, устройства, сигналы, метки. */
    void overviewMatchesFullDecode()
    {
        QTemporaryDir dir;
        const QStringList paths = writeArchive(QDir(dir.path()));
        Registry full;
        Ingest fullIngest(&full);
        CaptureFileInfo info;
        ArchiveReader reader;
        QString error;

        QVERIFY(loadCaptureFiles(paths, &full, &fullIngest, &info));

        /* Метка во второй части: 5 с от её начала. */
        {
            MarkStore marks;
            Mark mark;

            mark.start = 5 * kSec;
            mark.text = QStringLiteral("во второй части");
            marks.add(mark);
            QVERIFY(marks.save(MarkStore::markFileFor(paths[1])));
        }

        QVERIFY2(reader.open(paths, readerOptions(), IndexProgress(), &error), qPrintable(error));
        QCOMPARE(reader.files(), paths);
        QCOMPARE(reader.durationUs(), full.now());
        QCOMPARE(reader.startWallMs(), info.startWallMs);
        QVERIFY(reader.parts()[3].capture.damaged);
        QVERIFY(reader.note().contains(QFileInfo(paths[3]).fileName()));

        for (int i = 0; i < 4; i++) {
            QCOMPARE(reader.parts()[i].startUs(), info.parts[i].offsetUs);
            QCOMPARE(reader.parts()[i].endUs(), info.parts[i].endUs());
            QCOMPARE(reader.parts()[i].chained, i > 0);
        }

        QCOMPARE(reader.gaps().size(), 1);
        QCOMPARE(reader.gaps()[0].startUs, info.parts[1].endUs());
        QCOMPARE(reader.gaps()[0].endUs, info.parts[2].offsetUs);
        QCOMPARE(reader.partAt(-1), -1);
        QCOMPARE(reader.partAt(130 * kSec), 1);
        QCOMPARE(reader.partAt(150 * kSec), 2);

        QCOMPARE(reader.marks().size(), 1);
        QCOMPARE(reader.marks()[0].start, info.parts[1].offsetUs + 5 * kSec);

        QCOMPARE(reader.deviceCount(), full.deviceCount());

        for (int d = 0; d < full.deviceCount(); d++) {
            const DeviceInfo &a = full.device(d);
            const int id = reader.findDevice(a.name);

            QVERIFY(id >= 0);

            const ArchiveDevice &b = reader.device(id);

            QCOMPARE(b.origin, a.origin);
            QCOMPARE(b.packets, a.stats.packets);
            QCOMPARE(b.lostPackets, a.stats.lostPackets);
            QCOMPARE(b.duplicates, a.stats.duplicates);
            QCOMPARE(b.undecoded, a.stats.undecoded);

            const QVector<ClockSegment> &segments = a.clock.segments();
            QVector<TimeUs> restarts;

            QVERIFY2(b.segments.size() == segments.size(), qPrintable(a.name));

            for (int i = 0; i < segments.size(); i++) {
                QCOMPARE(b.segments[i].startPc, segments[i].startPc);
                QCOMPARE(b.segments[i].endPc, segments[i].endPc);
                QCOMPARE(b.segments[i].epoch, segments[i].epoch);

                if (i > 0 && segments[i].epoch != segments[i - 1].epoch) {
                    restarts.append(segments[i].startPc);
                }
            }

            QCOMPARE(b.restarts, restarts);
        }

        QCOMPARE(reader.signalCount(), full.signalCount());

        for (int i = 0; i < full.signalCount(); i++) {
            const SignalInfo &a = full.signal(i);
            const int id = reader.findSignal(a.path);

            QCOMPARE(id, i);
            QCOMPARE(reader.signal(id).kind, a.kind);
            QCOMPARE(reader.signal(id).unit, a.unit);
            QCOMPARE(reader.signal(id).scale, a.scale);
            QCOMPARE(reader.device(reader.signalDevice(id)).name, full.device(full.group(a.group).device).name);
            QCOMPARE(bool(reader.signal(id).texts), bool(a.texts));
        }

        /* Повторное открытие с готовыми индексами ничего не строит. */
        ArchiveReader again;

        QVERIFY(again.open(paths, readerOptions()));
        QCOMPARE(again.indexReport().valid, 4);
        QCOMPARE(again.indexReport().built, 0);
    }

    /* Отмена загрузки участка и загрузка в другом потоке. */
    void cancelAndBackgroundLoad()
    {
        QTemporaryDir dir;
        const QStringList paths = writeArchive(QDir(dir.path()));
        auto reader = std::make_shared<ArchiveReader>();
        QString error;
        Registry full;
        Ingest fullIngest(&full);

        QVERIFY(loadCaptureFiles(paths, &full, &fullIngest));
        QVERIFY2(reader->open(paths, readerOptions(), IndexProgress(), &error), qPrintable(error));

        /* Отмена через ход. */
        int calls = 0;
        const std::unique_ptr<ArchiveWindow> none = reader->loadWindow(10 * kSec, 200 * kSec, &error, [&](qint64, qint64) {
            return ++calls < 5;
        });

        QVERIFY(!none);
        QVERIFY(!error.isEmpty());
        QCOMPARE(calls, 5);

        /* Отмена открытия. */
        ArchiveReader cancelled;

        QVERIFY(!cancelled.open(paths, readerOptions(), [](qint64, qint64) { return false; }, &error));
        QVERIFY(!cancelled.isOpen());

        /* Фоновая загрузка: участок приходит в поток загрузчика и совпадает с полным разбором. */
        ArchiveWindowLoader loader(reader);
        QSignalSpy finished(&loader, &ArchiveWindowLoader::finished);
        QSignalSpy progress(&loader, &ArchiveWindowLoader::progress);

        const quint64 first = loader.load(20 * kSec, 90 * kSec);
        const quint64 second = loader.load(150 * kSec, 230 * kSec); // первый отменяется

        QVERIFY(second > first);
        QTRY_COMPARE(finished.size(), 2);
        QVERIFY(!loader.isLoading());

        bool okFirst = true;
        bool okSecond = false;

        for (const QList<QVariant> &args : qAsConst(finished)) {
            if (args[0].toULongLong() == first) {
                okFirst = args[1].toBool();
            } else if (args[0].toULongLong() == second) {
                okSecond = args[1].toBool();
            }
        }

        QVERIFY(!okFirst);
        QVERIFY(okSecond);
        QVERIFY(progress.size() > 0);

        std::unique_ptr<ArchiveWindow> window = loader.takeWindow();

        QVERIFY(window);
        QVERIFY(!loader.takeWindow());
        QCOMPARE(window->registry().thread(), QThread::currentThread());
        QVERIFY2(compareWindow(full, window->registry(), 150 * kSec, 230 * kSec).isEmpty(), "фоновый участок");

        /* Отмена на ходу. */
        finished.clear();

        const quint64 third = loader.load(0, 250 * kSec);

        loader.cancel();
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(finished[0][0].toULongLong(), third);
        QVERIFY(!finished[0][1].toBool());
        QVERIFY(!loader.takeWindow());

        /* Несколько потоков сразу читают один архив: участки те же. */
        std::atomic<int> bad{0};
        QVector<QThread *> threads;

        for (int t = 0; t < 4; t++) {
            threads.append(new FnThread([&, t] {
                for (int i = 0; i < 10; i++) {
                    const TimeUs from = (t * 37 + i * 23) % 240 * kSec;
                    const std::unique_ptr<ArchiveWindow> w = reader->loadWindow(from, from + 15 * kSec);

                    if (!w || !compareWindow(full, w->registry(), from, from + 15 * kSec).isEmpty()) {
                        bad++;
                    }

                    if (reader->signalSummary(0, 0, 250 * kSec, 5 * kSec).size() != 50) {
                        bad++;
                    }
                }
            }));
            threads.last()->start();
        }

        for (QThread *t : threads) {
            QVERIFY(t->wait(60000));
            delete t;
        }

        QCOMPARE(bad.load(), 0);
    }

    /* Player по участкам: переход к любому моменту и воспроизведение дают то же, что архив целиком. */
    void playerByPartsMatchesWhole()
    {
        QTemporaryDir dir;
        const QStringList paths = writeArchive(QDir(dir.path()), 600 * kMs);
        Player whole;
        Player parts;
        QString error;

        whole.setArchiveMode(Player::ArchiveMode::Whole);
        parts.setArchiveMode(Player::ArchiveMode::ByParts);
        parts.setArchiveOptions(readerOptions());

        QVERIFY(!paths.isEmpty());
        QVERIFY2(whole.open(paths, &error), qPrintable(error));
        QVERIFY2(parts.open(paths, &error), qPrintable(error));
        QVERIFY(parts.isByParts() && parts.archive());
        QVERIFY(!whole.isByParts() && !whole.archive());
        QCOMPARE(parts.duration(), whole.duration());
        QCOMPARE(parts.files(), whole.files());
        QCOMPARE(parts.originWallMs(), whole.originWallMs());

        QString diff = compareState(whole, parts);

        QVERIFY2(diff.isEmpty(), qPrintable(QStringLiteral("начало: ") + diff));

        /* Вперёд и назад вразброс, через стыки частей и промежуток. */
        TimeUs t = 0;

        for (int i = 0; i < 300; i++) {
            t = (t + 37 * kSec + 123457) % (whole.duration() + 1);

            if (i % 7 == 0) {
                t = qMax<TimeUs>(0, t - 2 * kSec); // чуть назад - внутри того же участка
            }

            whole.seek(t);
            parts.seek(t);
            diff = compareState(whole, parts);
            QVERIFY2(diff.isEmpty(), qPrintable(QStringLiteral("%1 мкс: ").arg(t) + diff));
        }

        /* Шкала устройств - из индексов, та же. */
        const QVector<Player::DeviceTimeline> a = whole.timeline();
        const QVector<Player::DeviceTimeline> b = parts.timeline();

        QCOMPARE(a.size(), b.size());

        for (int i = 0; i < a.size(); i++) {
            QCOMPARE(b[i].device, a[i].device);
            QCOMPARE(b[i].restarts, a[i].restarts);
            QCOMPARE(b[i].reception.size(), a[i].reception.size());

            for (int k = 0; k < a[i].reception.size(); k++) {
                QCOMPARE(b[i].reception[k].startUs, a[i].reception[k].startUs);
                QCOMPARE(b[i].reception[k].endUs, a[i].reception[k].endUs);
            }
        }

        /* Смены и история: по участкам разбирается нужный кусок. */
        for (const QString &path : {QStringLiteral("3A/LOGIC/FSM"), QStringLiteral("3A/CH/STATE"), QStringLiteral("7A/CH/ADC"),
                                    QStringLiteral("3A/LOG/TEXT"), QStringLiteral("5A/CH/MODE")}) {
            for (const TimeUs at : {-kSec, TimeUs(0), 1070 * kMs, 30 * kSec, 59999 * kMs, 117 * kSec, 130 * kSec, 170 * kSec,
                                    209 * kSec, 249 * kSec}) {
                const QString where = QStringLiteral("%1 на %2 мкс").arg(path).arg(at);

                QVERIFY2(parts.nextChange(path, at) == whole.nextChange(path, at), qPrintable(where));
                QVERIFY2(parts.previousChange(path, at) == whole.previousChange(path, at), qPrintable(where));
                QCOMPARE(historyText(parts.history(path, at, at + 50 * kSec)), historyText(whole.history(path, at, at + 50 * kSec)));
            }

            QCOMPARE(historyText(parts.history(path, 0, whole.duration(), 70)), historyText(whole.history(path, 0, whole.duration(), 70)));
            QCOMPARE(parts.history(path, 0, whole.duration()).size(), whole.history(path, 0, whole.duration()).size());
        }

        /* Экспорт участка - тот же файл. */
        CsvExportOptions options;

        options.signalPaths = QStringList({QStringLiteral("3A/CH/STATE"), QStringLiteral("7A/CH/ADC"), QStringLiteral("3A/LOG/TEXT")});
        options.form = CsvForm::Long;
        options.from = 100 * kSec;
        options.to = 180 * kSec;

        QVERIFY(whole.exportCsv(dir.filePath(QStringLiteral("a.csv")), options));
        QVERIFY(parts.exportCsv(dir.filePath(QStringLiteral("b.csv")), options));

        QFile fa(dir.filePath(QStringLiteral("a.csv")));
        QFile fb(dir.filePath(QStringLiteral("b.csv")));

        QVERIFY(fa.open(QIODevice::ReadOnly) && fb.open(QIODevice::ReadOnly));
        QCOMPARE(fb.readAll(), fa.readAll());

        /* Воспроизведение с начала: на каждом шаге то же, что переход туда; все перезапуски сообщены. */
        QSignalSpy restarts(&parts, &StateView::deviceRestarted);
        QSignalSpy finished(&parts, &Player::finished);
        int steps = 0;
        QString playDiff;

        connect(&parts, &Player::positionChanged, this, [&](const TimeUs position) {
            whole.seek(position);
            steps++;

            if (playDiff.isEmpty()) {
                const QString d = compareState(whole, parts, false);

                playDiff = d.isEmpty() ? QString() : QStringLiteral("%1 мкс: ").arg(position) + d;
            }
        });

        parts.seek(0);
        parts.setUpdateRateHz(100);
        parts.setSpeed(100);
        parts.play();
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 20000);
        QVERIFY2(playDiff.isEmpty(), qPrintable(playDiff));
        QVERIFY(steps > 5); // под нагрузкой шагов меньше: шаг идёт по часам, а не по числу тиков

        QVector<QPair<QString, TimeUs>> expected;
        QVector<QPair<QString, TimeUs>> got;

        for (const Player::DeviceTimeline &line : a) {
            for (const TimeUs at : line.restarts) {
                expected.append({line.device, at});
            }
        }

        for (const QList<QVariant> &args : qAsConst(restarts)) {
            got.append({args[0].toString(), args[1].value<TimeUs>()});
        }

        std::sort(expected.begin(), expected.end());
        std::sort(got.begin(), got.end());
        QVERIFY(!expected.isEmpty());
        QCOMPARE(got, expected);
    }

    /*
     * Экспорт кусками (ArchiveReader::exportCsv): мелкие куски, через стыки частей и
     * промежуток, сигналы, появляющиеся позже начала, - тот же файл, что у полного
     * разбора; отмена - файла нет.
     */
    void exportByChunks()
    {
        QTemporaryDir dir;
        const QStringList paths = writeArchive(QDir(dir.path()));
        Registry full;
        Ingest fullIngest(&full);
        ArchiveReader reader;
        QString error;

        QVERIFY(loadCaptureFiles(paths, &full, &fullIngest));
        QVERIFY2(reader.open(paths, readerOptions(), IndexProgress(), &error), qPrintable(error));

        const auto read = [](const QString &path) {
            QFile file(path);

            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };

        CsvExportOptions options;

        options.signalPaths = QStringList({QStringLiteral("3A/CH/STATE"), QStringLiteral("7A/CH/ADC"), QStringLiteral("3A/LOG/TEXT"),
                                           QStringLiteral("3A/LOGIC/FSM"), QStringLiteral("5A/CH/MODE"), QStringLiteral("3A/ENV/TEMP")});
        options.time = CsvTime::Both;
        options.raw = true;

        for (const TimeMode mode : {TimeMode::Pc, TimeMode::Device}) {
            for (const CsvForm form : {CsvForm::Wide, CsvForm::Long}) {
                for (const auto &range : {qMakePair(-CsvExportOptions::kUnbounded, CsvExportOptions::kUnbounded),
                                          qMakePair(TimeUs(55 * kSec), TimeUs(175 * kSec)), qMakePair(TimeUs(0), TimeUs(30 * kSec))}) {
                    const QString where = QStringLiteral("режим %1, форма %2, [%3, %4]")
                                              .arg(int(mode))
                                              .arg(int(form))
                                              .arg(range.first)
                                              .arg(range.second);

                    options.timeMode = mode;
                    options.form = form;
                    options.from = range.first;
                    options.to = range.second;

                    const QString expected = dir.filePath(QStringLiteral("full.csv"));
                    const QString got = dir.filePath(QStringLiteral("chunks.csv"));

                    QVERIFY(exportCsvFile(full, options, expected).ok);

                    const CsvExportResult result = reader.exportCsv(options, got, CsvProgress(), 7 * kSec);

                    QVERIFY2(result.ok, qPrintable(where + QStringLiteral(": ") + result.error));
                    QVERIFY2(read(got) == read(expected), qPrintable(where));
                }
            }
        }

        /* Отмена посреди - файла нет. */
        int calls = 0;
        const QString cancelled = dir.filePath(QStringLiteral("cancelled.csv"));
        const CsvExportResult result =
            reader.exportCsv(options, cancelled, [&calls](qint64, qint64) { return ++calls < 3; }, 7 * kSec);

        QVERIFY(!result.ok);
        QVERIFY(result.cancelled);
        QVERIFY(result.error.isEmpty());
        QVERIFY(!QFileInfo::exists(cancelled));
    }

    /* Агент на архиве по участкам: обзор, сводка без разбора, подробный участок по запросу. */
    void agentToolsByParts()
    {
        QTemporaryDir dir;
        const QStringList paths = writeArchive(QDir(dir.path()));
        Registry full;
        Ingest fullIngest(&full);
        MarkStore fullMarks;
        CaptureQuery reference(&full, &fullMarks);
        Engine engine;
        QString error;

        QVERIFY(loadCaptureFiles(paths, &full, &fullIngest));
        QVERIFY2(engine.openArchive(paths, readerOptions(), IndexProgress(), &error), qPrintable(error));
        QVERIFY(engine.archive());
        QCOMPARE(engine.captureState(), Engine::CaptureState::File);
        QCOMPARE(engine.captureFiles(), paths);

        /* В реестре - очертание: те же устройства и сигналы, без истории, значение на конец архива, часы на конце. */
        const Registry &outline = *engine.registry();

        QCOMPARE(outline.signalCount(), full.signalCount());
        QCOMPARE(outline.deviceCount(), full.deviceCount());
        QCOMPARE(outline.now(), full.now());
        QVERIFY(!outline.clockRunning());

        for (int i = 0; i < full.signalCount(); i++) {
            const SignalInfo &a = full.signal(i);
            const int id = outline.findSignal(a.path);

            QVERIFY2(id >= 0, qPrintable(a.path));

            const SignalInfo &b = outline.signal(id);

            QCOMPARE(b.kind, a.kind);
            QVERIFY(b.series.size() <= 1);

            if (a.series.isEmpty() || a.path == kAdc5) {
                continue;
            }

            QCOMPARE(Registry::formatValue(b, b.series.lastValue()), Registry::formatValue(a, a.series.lastValue()));
        }

        for (int i = 0; i < full.deviceCount(); i++) {
            const DeviceInfo &a = full.device(i);
            const DeviceInfo &b = outline.device(i);

            QCOMPARE(b.name, a.name);
            QCOMPARE(b.stats.packets, a.stats.packets);
            QCOMPARE(b.clock.restarts(), a.clock.restarts());
        }

        QVERIFY(!engine.saveCapture(dir.filePath(QStringLiteral("one.umrec")), &error));
        QVERIFY(error.contains(QStringLiteral("по участкам")));

        CaptureQuery query(engine.registry(), engine.marks());

        query.setArchive(engine.archive(), true);
        query.setWindowLimitUs(100 * kSec);
        QVERIFY(query.isWindowed());

        /* Обзор - и через capture_info. */
        QJsonObject r = callTool(query, QStringLiteral("capture_info"), QJsonObject(), &error);

        QVERIFY2(error.isEmpty(), qPrintable(error));
        QVERIFY(r.value(QStringLiteral("by_parts")).toBool());
        QCOMPARE(r.value(QStringLiteral("parts")).toArray().size(), 4);
        QCOMPARE(r.value(QStringLiteral("parts_total")).toInt(), 4);
        QCOMPARE(r.value(QStringLiteral("gaps")).toArray().size(), 1);
        QCOMPARE(r.value(QStringLiteral("duration_us")).toDouble(), double(full.now()));
        QCOMPARE(r.value(QStringLiteral("devices")).toArray().size(), full.deviceCount());
        QVERIFY(r.value(QStringLiteral("loaded_window")).isNull());

        r = callTool(query, QStringLiteral("archive_overview"), QJsonObject(), &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));

        for (const QJsonValue v : r.value(QStringLiteral("devices")).toArray()) {
            const QJsonObject d = v.toObject();
            int id = -1;

            for (int i = 0; i < full.deviceCount(); i++) {
                id = (full.device(i).name == d.value(QStringLiteral("name")).toString()) ? i : id;
            }

            QVERIFY(id >= 0);
            QCOMPARE(qint64(d.value(QStringLiteral("packets")).toDouble()), qint64(full.device(id).stats.packets));
            QCOMPARE(d.value(QStringLiteral("restarts")).toInt(), int(full.device(id).clock.restarts()));
        }

        /* Подробные инструменты без участка - подсказка. */
        callTool(query, QStringLiteral("value_at"),
                 QJsonObject{{QStringLiteral("signals"), QJsonArray{QStringLiteral("3A/CH/ADC")}}, {QStringLiteral("time_us"), 5000000}},
                 &error);
        QVERIFY2(error.contains(QStringLiteral("load_window")), qPrintable(error));

        /* list_signals без участка - сигналы всего архива. */
        r = callTool(query, QStringLiteral("list_signals"), QJsonObject(), &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(r.value(QStringLiteral("total")).toInt(), full.signalCount());

        /* Сводка за весь архив: смены и счётчики - как у полного разбора. */
        const QString adc = QStringLiteral("3A/CH/ADC");

        r = callTool(query, QStringLiteral("archive_summary"),
                     QJsonObject{{QStringLiteral("signals"), QJsonArray{adc, QStringLiteral("3A/LOG/TEXT")}},
                                 {QStringLiteral("devices"), QJsonArray{QStringLiteral("3A")}}},
                     &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));

        const QJsonArray sigs = r.value(QStringLiteral("signals")).toArray();
        const SignalInfo &adcInfo = full.signal(full.findSignal(adc));
        const SignalInfo &text = full.signal(full.findSignal(QStringLiteral("3A/LOG/TEXT")));
        const QJsonObject adcTotal = sigs[0].toObject().value(QStringLiteral("total")).toObject();

        QCOMPARE(qint64(adcTotal.value(QStringLiteral("changes")).toDouble()), qint64(adcInfo.series.size()));
        QCOMPARE(adcTotal.value(QStringLiteral("last")).toObject().value(QStringLiteral("text")).toString(),
                 Registry::formatValue(adcInfo, adcInfo.series.lastValue()));
        QCOMPARE(sigs[1].toObject().value(QStringLiteral("total")).toObject().value(QStringLiteral("last")).toObject().value(QStringLiteral("text")).toString(),
                 text.texts->at(text.series.lastValue()));

        const QJsonObject device = r.value(QStringLiteral("devices")).toArray()[0].toObject().value(QStringLiteral("total")).toObject();

        QCOMPARE(qint64(device.value(QStringLiteral("packets")).toDouble()), qint64(full.device(0).stats.packets));
        QCOMPARE(qint64(device.value(QStringLiteral("lost_packets")).toDouble()), qint64(full.device(0).stats.lostPackets));

        /* По интервалам: их сумма - итог. */
        r = callTool(query, QStringLiteral("archive_summary"),
                     QJsonObject{{QStringLiteral("signals"), QJsonArray{adc}},
                                 {QStringLiteral("from_us"), 0},
                                 {QStringLiteral("to_us"), 249999999},
                                 {QStringLiteral("resolution_us"), 25000000}},
                     &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));

        const QJsonArray buckets = r.value(QStringLiteral("signals")).toArray()[0].toObject().value(QStringLiteral("buckets")).toArray();
        qint64 sum = 0;

        QCOMPARE(buckets.size(), 10);
        QCOMPARE(r.value(QStringLiteral("resolution_us")).toDouble(), 25000000.0);

        for (const QJsonValue v : buckets) {
            sum += qint64(v.toObject().value(QStringLiteral("changes")).toDouble());
        }

        QCOMPARE(sum, qint64(adcInfo.series.size()));
        QVERIFY(!buckets[5].toObject().value(QStringLiteral("covered")).toBool()); // 125..150 с - промежуток

        callTool(query, QStringLiteral("archive_summary"),
                 QJsonObject{{QStringLiteral("signals"), QJsonArray{adc}}, {QStringLiteral("resolution_us"), 5000000},
                             {QStringLiteral("limit"), 10}},
                 &error);
        QVERIFY2(error.contains(QStringLiteral("resolution_us")), qPrintable(error));

        /* Участок: не длиннее предела; дальше подробные инструменты - как на полном разборе в его пределах. */
        callTool(query, QStringLiteral("load_window"), QJsonObject{{QStringLiteral("from_us"), 0}, {QStringLiteral("to_us"), 200000000}}, &error);
        QVERIFY2(error.contains(QStringLiteral("max_window_us")), qPrintable(error));

        r = callTool(query, QStringLiteral("load_window"),
                     QJsonObject{{QStringLiteral("from_us"), 150000000}, {QStringLiteral("to_us"), 199999999}}, &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QVERIFY(r.value(QStringLiteral("exact")).toBool());
        QVERIFY(r.value(QStringLiteral("samples")).toDouble() > 0);
        QVERIFY(query.window());

        const QJsonObject inside{{QStringLiteral("signal"), QStringLiteral("3A/CH/STATE")},
                                 {QStringLiteral("from_us"), 150000000},
                                 {QStringLiteral("to_us"), 199999999},
                                 {QStringLiteral("limit"), 2000}};
        QString refError;
        const QJsonObject want = callTool(reference, QStringLiteral("changes"), inside, &refError);

        r = callTool(query, QStringLiteral("changes"), QJsonObject{{QStringLiteral("signal"), QStringLiteral("3A/CH/STATE")},
                                                                   {QStringLiteral("limit"), 2000}},
                     &error);
        QVERIFY2(error.isEmpty() && refError.isEmpty(), qPrintable(error + refError));
        QCOMPARE(r.value(QStringLiteral("changes")).toArray(), want.value(QStringLiteral("changes")).toArray());
        QCOMPARE(r.value(QStringLiteral("window")).toObject().value(QStringLiteral("from_us")).toDouble(), 150000000.0);

        for (const QString &tool : {QStringLiteral("stats"), QStringLiteral("durations")}) {
            const QJsonObject args{{QStringLiteral("signal"), adc}, {QStringLiteral("from_us"), 160000000}, {QStringLiteral("to_us"), 190000000}};
            QJsonObject got = callTool(query, tool, args, &error);
            const QJsonObject ref = callTool(reference, tool, args, &refError);

            QVERIFY2(error.isEmpty() && refError.isEmpty(), qPrintable(error + refError));
            got.remove(QStringLiteral("window"));
            QCOMPARE(got, ref);
        }

        r = callTool(query, QStringLiteral("value_at"),
                     QJsonObject{{QStringLiteral("signals"), QJsonArray{QStringLiteral("3A/LOGIC/FSM")}}, {QStringLiteral("time_us"), 160000000}},
                     &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(r.value(QStringLiteral("values")).toArray()[0].toObject().value(QStringLiteral("text")).toString(),
                 callTool(reference, QStringLiteral("value_at"),
                          QJsonObject{{QStringLiteral("signals"), QJsonArray{QStringLiteral("3A/LOGIC/FSM")}}, {QStringLiteral("time_us"), 160000000}},
                          &refError)
                     .value(QStringLiteral("values"))
                     .toArray()[0]
                     .toObject()
                     .value(QStringLiteral("text"))
                     .toString());

        /* Вне участка - ошибка с подсказкой. */
        callTool(query, QStringLiteral("value_at"),
                 QJsonObject{{QStringLiteral("signals"), QJsonArray{adc}}, {QStringLiteral("time_us"), 10000000}}, &error);
        QVERIFY2(error.contains(QStringLiteral("outside the loaded window")), qPrintable(error));
        callTool(query, QStringLiteral("stats"),
                 QJsonObject{{QStringLiteral("signal"), adc}, {QStringLiteral("from_us"), 100000000}}, &error);
        QVERIFY2(error.contains(QStringLiteral("outside the loaded window")), qPrintable(error));

        /* Метка агента - в файл меток своей части. */
        r = callTool(query, QStringLiteral("add_mark"),
                     QJsonObject{{QStringLiteral("kind"), QStringLiteral("point")}, {QStringLiteral("start_us"), 160000000},
                                 {QStringLiteral("text"), QStringLiteral("here")}},
                     &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QVERIFY(QFile::exists(MarkStore::markFileFor(paths[2])));

        /* Архив при полном разборе: обзор и сводка есть, участок не нужен. */
        CaptureQuery wholeQuery(&full, &fullMarks);

        callTool(wholeQuery, QStringLiteral("archive_overview"), QJsonObject(), &error);
        QVERIFY2(error.contains(QStringLiteral("No archive")), qPrintable(error));
        wholeQuery.setArchive(engine.archive(), false);
        r = callTool(wholeQuery, QStringLiteral("archive_overview"), QJsonObject(), &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QVERIFY(!r.value(QStringLiteral("by_parts")).toBool());
        callTool(wholeQuery, QStringLiteral("load_window"), QJsonObject{{QStringLiteral("from_us"), 0}, {QStringLiteral("to_us"), 1000}}, &error);
        QVERIFY2(error.contains(QStringLiteral("whole capture")), qPrintable(error));
        r = callTool(wholeQuery, QStringLiteral("changes"), inside, &error);
        QVERIFY2(error.isEmpty() && !r.contains(QStringLiteral("window")), qPrintable(error));

        /* Новый захват из файлов забывает архив. */
        QVERIFY(engine.openCaptures(paths));
        QVERIFY(!engine.archive());
    }
};

QTEST_MAIN(TestArchiveReader)

#include "tst_archivereader.moc"
