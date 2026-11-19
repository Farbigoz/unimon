#include "unimon/core/trace.h"

#include <QtTest>

using namespace um;

namespace {

constexpr TimeUs kMs = 1000;
constexpr TimeUs kSec = 1000000;
constexpr TimeUs kT0 = 100 * kSec; // время приёма первого пакета
constexpr TimeUs kHold = kSec;     // сколько устройство считается живым после последнего пакета

/* Устройство с одним сигналом: настоящие часы и настоящая история. */
struct Source {
    DeviceClock clock;
    SignalSeries series;
    TimeUs pc = kT0;
    quint32 tick = 5000;

    void advance(const int ms)
    {
        pc += ms * kMs;
        tick += static_cast<quint32>(ms);
    }

    /* Пакет без нашего сигнала: часы устройства идут, история не меняется. */
    void idle() { clock.feed(pc, TimeUs(tick) * kMs); }

    /* Пакет со значением сигнала; lag - задержка приёма на ПК. */
    void send(const qint64 value, const TimeUs lag = 0)
    {
        const DeviceClock::Stamp stamp = clock.feed(pc + lag, TimeUs(tick) * kMs);

        series.append(pc + lag, stamp.dev, value, stamp.generation);
    }

    /* Ровный поток: пакет с этим значением каждые stepMs. */
    void stream(const qint64 value, const int packets, const int stepMs = 10)
    {
        for (int i = 0; i < packets; i++) {
            advance(stepMs);
            send(value);
        }
    }

    void idleStream(const int packets, const int stepMs = 10)
    {
        for (int i = 0; i < packets; i++) {
            advance(stepMs);
            idle();
        }
    }
};

/* Полсекунды приёма: 1 с начала, 2 с 100 мс, 3 с 300 мс. */
void fillSteady(Source &s)
{
    s.send(1);
    s.stream(1, 9);
    s.stream(2, 20);
    s.stream(3, 21);
}

/*
 * Пакеты раз в 100 мс, второй и четвёртый задержались на ПК на 30 и 20 мс:
 * по времени ПК и по времени устройства отсчёты стоят в разных местах.
 */
void fillLagged(Source &s)
{
    s.send(1);
    s.advance(100);
    s.send(2, 30 * kMs);
    s.advance(100);
    s.send(3);
    s.advance(100);
    s.send(3, 20 * kMs);
}

/* Долгие значения, между ними пачка из пяти миллисекундных и одно одиночное короткое. */
void fillBursty(Source &s)
{
    s.send(0);
    s.stream(0, 10);

    for (const qint64 value : {5, 2, 9, 4, 7}) {
        s.stream(value, 1, 1);
    }

    s.stream(1, 1, 1);
    s.stream(1, 10);
    s.stream(8, 1, 1);
    s.stream(6, 1, 1);
    s.stream(6, 10);
}

/* Секунда работы, перезапуск на 900 мс, после него сигнал приходит с прежним значением. */
void fillRestarted(Source &s)
{
    s.send(1);
    s.stream(1, 50);
    s.stream(2, 50);

    s.pc += 900 * kMs;
    s.tick = 3;
    s.send(2);
    s.stream(2, 10);
    s.stream(8, 10);
}

/*
 * Перезапуск "вплотную": первый пакет новой эпохи отправлен в момент последнего
 * пакета старой, но задержался на ПК на 5 мс. По времени устройства эпохи
 * стыкуются без зазора, по времени ПК между ними 5 мс.
 */
void fillRestartedBackToBack(Source &s)
{
    s.send(1);
    s.stream(1, 9);
    s.stream(2, 2);

    s.tick = 0;
    s.send(5, 5 * kMs);
    s.stream(6, 11);
}

/* Время относительно первого пакета, в миллисекундах. */
QString ms(const TimeUs t)
{
    const TimeUs rel = t - kT0;

    return (rel % kMs == 0) ? QString::number(rel / kMs) : QString::number(double(rel) / kMs, 'f', 3);
}

/*
 * Отрезки одной строкой, чтобы сравнивать их целиком и видеть расхождение в
 * отчёте теста. Постоянный отрезок: "начало..конец=значение", плотный:
 * "начало..конец=первое>последнее[мин..макс]xЧисло".
 */
QString describe(const QVector<TraceRun> &runs)
{
    QStringList parts;

    for (const TraceRun &r : runs) {
        QString text = QStringLiteral("%1..%2=").arg(ms(r.start), ms(r.end));

        if (r.samples == 1 && r.min == r.first && r.max == r.first && r.last == r.first) {
            text += QString::number(r.first);
        } else {
            text += QStringLiteral("%1>%2[%3..%4]x%5").arg(r.first).arg(r.last).arg(r.min).arg(r.max).arg(r.samples);
        }

        parts.append(text);
    }

    return parts.join(QStringLiteral("; "));
}

/* Интервалы приёма одной строкой: "начало..конец/эпоха". */
QString describe(const QVector<AxisSpan> &spans)
{
    QStringList parts;

    for (const AxisSpan &s : spans) {
        parts.append(QStringLiteral("%1..%2/%3").arg(ms(s.start), ms(s.end)).arg(s.epoch));
    }

    return parts.join(QStringLiteral("; "));
}

/* Отрезки луча в окне [fromMs, toMs) от первого пакета; "сейчас" - через sinceLast после последнего пакета. */
QString runs(const Source &s, const TimeMode mode, const double fromMs, const double toMs, const TimeUs minRun = kMs,
             const TimeUs sinceLast = 0)
{
    const TraceReader reader(s.series, s.clock, mode);
    const QVector<AxisSpan> spans = axisSpans(s.clock, mode, s.clock.lastPc() + sinceLast, kHold);
    QVector<TraceRun> out;

    collectRuns(reader, spans, kT0 + qRound64(fromMs * kMs), kT0 + qRound64(toMs * kMs), minRun, out);

    return describe(out);
}

const TimeMode kBothModes[] = {TimeMode::Pc, TimeMode::Device};

/* Сигнал, меняющийся на каждом пакете: count отсчётов через stepMs, значение - номер по модулю period. */
void fillChanging(Source &s, const int count, const int stepMs, const int period = 0)
{
    s.send(0);

    for (int i = 1; i < count; i++) {
        s.advance(stepMs);
        s.send(period > 0 ? i % period : i);
    }
}

/*
 * Три сегмента часов: приём, перерыв на 5 с (та же эпоха), перезапуск на 900 мс.
 * Значение меняется на каждом пакете: отсчёты 0..20, 21..31 и 32..42.
 */
void fillThreeSegments(Source &s)
{
    fillChanging(s, 21, 10);

    s.advance(5000);
    s.send(100);

    for (int i = 1; i <= 10; i++) {
        s.advance(10);
        s.send(100 + i);
    }

    s.pc += 900 * kMs;
    s.tick = 3;
    s.send(200);

    for (int i = 1; i <= 10; i++) {
        s.advance(10);
        s.send(200 + i);
    }
}

/*
 * Перезапуск "внахлёст". Все пакеты старой эпохи задержались на ПК на 30 мс,
 * поэтому на оси времени устройства она сдвинута вправо на эти 30 мс. Новая эпоха
 * привязана точно (задержался только её первый пакет) и начинается на оси за
 * 20 мс до конца старой: время отсчётов на стыке идёт назад. Значения старой
 * эпохи 0..count-1, новой 1000..1000+count-1.
 */
void fillRestartedOverlapping(Source &s, const int count, const int stepMs)
{
    const TimeUs lag = 30 * kMs;

    s.send(0, lag);

    for (int i = 1; i < count; i++) {
        s.advance(stepMs);
        s.send(i, lag);
    }

    s.advance(10);
    s.tick = 0;
    s.send(1000, 25 * kMs);

    s.advance(30);
    s.send(1001);

    for (int i = 2; i < count; i++) {
        s.advance(stepMs);
        s.send(1000 + i);
    }
}

/* Отрезки луча записями, а не строкой; окно задано на оси, "сейчас" - момент последнего пакета. */
QVector<TraceRun> collect(const Source &s, const TimeMode mode, const TimeUs from, const TimeUs to, const TimeUs minRun)
{
    const TraceReader reader(s.series, s.clock, mode);
    const QVector<AxisSpan> spans = axisSpans(s.clock, mode, s.clock.lastPc(), kHold);
    QVector<TraceRun> out;

    collectRuns(reader, spans, from, to, minRun, out);

    return out;
}

QString describeOne(const QVector<TraceRun> &runs, const int i)
{
    return QStringLiteral("run %1 of %2: %3").arg(i).arg(runs.size()).arg(describe(QVector<TraceRun>{runs[i]}));
}

/*
 * Что не так с отрезками самими по себе: нулевая или отрицательная длина, выход
 * за окно, противоречивые поля. Пустая строка, если всё в порядке.
 */
QString runsDefect(const QVector<TraceRun> &runs, const TimeUs from, const TimeUs to)
{
    for (int i = 0; i < runs.size(); i++) {
        const TraceRun &r = runs[i];

        if (r.start >= r.end) {
            return QStringLiteral("empty or reversed ") + describeOne(runs, i);
        }

        if (r.start < from || r.end > to) {
            return QStringLiteral("outside the window ") + describeOne(runs, i);
        }

        if (r.samples < 1 || r.min > r.max || r.first < r.min || r.first > r.max || r.last < r.min || r.last > r.max) {
            return QStringLiteral("inconsistent ") + describeOne(runs, i);
        }
    }

    return QString();
}

/* Первое место, где соседние отрезки не стоят вплотную (дыра или наложение); пустая строка, если таких нет. */
QString gapDefect(const QVector<TraceRun> &runs)
{
    for (int i = 0; i + 1 < runs.size(); i++) {
        if (runs[i].end != runs[i + 1].start) {
            return QStringLiteral("gap or overlap after ") + describeOne(runs, i);
        }
    }

    return QString();
}

/*
 * Плотные отрезки ограничены по длине: не длиннее двух пикселей, а внутренние (не
 * крайние в окне) ещё и не короче одного. Пустая строка, если это так.
 */
QString lengthDefect(const QVector<TraceRun> &runs, const TimeUs minRun)
{
    for (int i = 0; i < runs.size(); i++) {
        const TimeUs length = runs[i].end - runs[i].start;
        const bool inner = (i > 0 && i + 1 < runs.size());

        if (length > 2 * minRun || (inner && length < minRun)) {
            return QStringLiteral("wrong length of ") + describeOne(runs, i);
        }
    }

    return QString();
}

int totalSamples(const QVector<TraceRun> &runs)
{
    int total = 0;

    for (const TraceRun &r : runs) {
        total += r.samples;
    }

    return total;
}

/*
 * Сколько отсчётов задевает окно [from, to) - прямым перебором по правилам из
 * trace.h: отрезок отсчёта тянется до следующего отсчёта той же эпохи, иначе до
 * конца последнего интервала приёма этой эпохи.
 */
int samplesInWindow(const TraceReader &reader, const QVector<AxisSpan> &spans, const TimeUs from, const TimeUs to)
{
    const int size = reader.size();
    int count = 0;

    for (int i = 0; i < size; i++) {
        const TimeUs start = reader.timeAt(i);
        const quint32 epoch = reader.epochAt(i);
        TimeUs end = start;

        if (i + 1 < size && reader.epochAt(i + 1) == epoch) {
            end = reader.timeAt(i + 1);
        } else {
            for (const AxisSpan &span : spans) {
                if (span.epoch == epoch) {
                    end = span.end;
                }
            }
        }

        if (end > start && start < to && end > from) {
            count++;
        }
    }

    return count;
}

/*
 * Ответы reader, который уже отвечал про другие отсчёты, против свежего reader и
 * против самих часов, у которых памяти между обращениями нет. Пустая строка, если
 * всё сходится.
 */
QString hintDefect(const TraceReader &reader, const Source &s, const TimeMode mode, const int i, const bool epochFirst)
{
    TimeUs time = 0;
    quint32 epoch = 0;

    if (epochFirst) {
        epoch = reader.epochAt(i);
        time = reader.timeAt(i);
    } else {
        time = reader.timeAt(i);
        epoch = reader.epochAt(i);
    }

    const TimeUs pc = s.series.pcAt(i);
    const int segment = s.clock.segmentAt(pc);
    const quint32 clockEpoch = (segment < 0) ? 0 : s.clock.segments()[segment].epoch;
    const TimeUs clockTime = (mode == TimeMode::Pc) ? pc : s.clock.toAxis(pc, s.series.devAt(i));

    const TimeUs freshTime = TraceReader(s.series, s.clock, mode).timeAt(i);
    const quint32 freshEpoch = TraceReader(s.series, s.clock, mode).epochAt(i);

    if (time != freshTime || time != clockTime) {
        return QStringLiteral("sample %1: time %2, fresh reader %3, clock %4")
            .arg(i)
            .arg(ms(time), ms(freshTime), ms(clockTime));
    }

    if (epoch != freshEpoch || epoch != clockEpoch) {
        return QStringLiteral("sample %1: epoch %2, fresh reader %3, clock %4")
            .arg(i)
            .arg(epoch)
            .arg(freshEpoch)
            .arg(clockEpoch);
    }

    return QString();
}

/* То же для всех отсчётов истории: сначала по порядку, потом с конца. */
QString hintDefectAll(const TraceReader &reader, const Source &s, const TimeMode mode)
{
    const int size = s.series.size();

    for (int i = 0; i < size; i++) {
        const QString defect = hintDefect(reader, s, mode, i, i % 2 == 0);

        if (!defect.isEmpty()) {
            return defect;
        }
    }

    for (int i = size - 1; i >= 0; i--) {
        const QString defect = hintDefect(reader, s, mode, i, i % 2 != 0);

        if (!defect.isEmpty()) {
            return defect;
        }
    }

    return QString();
}

} // namespace

class TestTrace : public QObject
{
    Q_OBJECT

private slots:
    void emptyClockHasNoSpans()
    {
        const DeviceClock clock;

        QVERIFY(axisSpans(clock, TimeMode::Pc, kT0, kHold).isEmpty());
        QVERIFY(axisSpans(clock, TimeMode::Device, kT0, kHold).isEmpty());
    }

    void spansFollowClockSegments()
    {
        Source s;

        /* Первый и последний пакеты задержались на ПК на 4 мс. */
        s.send(1, 4 * kMs);
        s.stream(1, 20);

        /* Кабель вынули на 5 с, потом устройство перезапустилось. */
        s.advance(5000);
        s.send(1);
        s.stream(1, 10);

        s.pc += 900 * kMs;
        s.tick = 3;
        s.send(1);
        s.stream(1, 9);
        s.advance(10);
        s.send(1, 4 * kMs);

        QCOMPARE(s.clock.segments().size(), 3);

        /* "Сейчас" далеко за последним пакетом: продления нет. */
        const TimeUs now = s.clock.lastPc() + 10 * kSec;

        QCOMPARE(describe(axisSpans(s.clock, TimeMode::Pc, now, kHold)),
                 QStringLiteral("4..200/0; 5200..5300/0; 6200..6304/1"));
        QCOMPARE(describe(axisSpans(s.clock, TimeMode::Device, now, kHold)),
                 QStringLiteral("0..200/0; 5200..5300/0; 6200..6300/1"));
    }

    void liveDeviceSpanIsExtendedToNow()
    {
        Source s;

        fillLagged(s);

        const TimeUs last = s.clock.lastPc();

        QCOMPARE(last, kT0 + 320 * kMs);

        /* Продлевается только последний интервал, в обоих режимах на одно и то же время. */
        QCOMPARE(describe(axisSpans(s.clock, TimeMode::Pc, last + 50 * kMs, kHold)), QStringLiteral("0..370/0"));
        QCOMPARE(describe(axisSpans(s.clock, TimeMode::Device, last + 50 * kMs, kHold)), QStringLiteral("0..350/0"));

        /* Ровно holdUs после последнего пакета устройство ещё живо. */
        QCOMPARE(describe(axisSpans(s.clock, TimeMode::Pc, last + kHold, kHold)), QStringLiteral("0..1320/0"));

        Source restarted;

        fillRestarted(restarted);
        QCOMPARE(describe(axisSpans(restarted.clock, TimeMode::Pc, restarted.clock.lastPc() + 200 * kMs, kHold)),
                 QStringLiteral("0..1000/0; 1900..2300/1"));
    }

    void silentDeviceSpanIsNotExtended()
    {
        Source s;

        fillLagged(s);

        const TimeUs last = s.clock.lastPc();

        for (const TimeMode mode : kBothModes) {
            const QString unextended = describe(axisSpans(s.clock, mode, last, kHold));

            /* Замолчало дольше holdUs: интервал кончается на последнем пакете. */
            QCOMPARE(describe(axisSpans(s.clock, mode, last + kHold + 1, kHold)), unextended);
            QCOMPARE(describe(axisSpans(s.clock, mode, last + 10 * kSec, kHold)), unextended);

            /* "Сейчас" раньше последнего пакета (экран смотрит в прошлое): укорачивать нельзя. */
            QCOMPARE(describe(axisSpans(s.clock, mode, last - 100 * kMs, kHold)), unextended);
        }

        QCOMPARE(describe(axisSpans(s.clock, TimeMode::Pc, last + 10 * kSec, kHold)), QStringLiteral("0..320/0"));
        QCOMPARE(describe(axisSpans(s.clock, TimeMode::Device, last + 10 * kSec, kHold)), QStringLiteral("0..300/0"));
    }

    void readerUsesReceiveTimeInPcMode()
    {
        Source s;

        fillLagged(s);

        const TraceReader reader(s.series, s.clock, TimeMode::Pc);

        QCOMPARE(reader.size(), 3);
        QCOMPARE(reader.timeAt(0), kT0);
        QCOMPARE(reader.timeAt(1), kT0 + 130 * kMs);
        QCOMPARE(reader.timeAt(2), kT0 + 200 * kMs);
        QCOMPARE(reader.valueAt(0), qint64(1));
        QCOMPARE(reader.valueAt(1), qint64(2));
        QCOMPARE(reader.valueAt(2), qint64(3));
        QCOMPARE(reader.epochAt(2), 0u);
    }

    void readerUsesDeviceTimeInDeviceMode()
    {
        Source s;

        fillLagged(s);

        const TraceReader reader(s.series, s.clock, TimeMode::Device);

        /* Задержка приёма на положение отсчёта не влияет. */
        QCOMPARE(reader.size(), 3);
        QCOMPARE(reader.timeAt(0), kT0);
        QCOMPARE(reader.timeAt(1), kT0 + 100 * kMs);
        QCOMPARE(reader.timeAt(2), kT0 + 200 * kMs);
        QCOMPARE(reader.valueAt(1), qint64(2));
    }

    void readerTakesEpochAndOffsetFromSegment()
    {
        Source s;

        fillRestartedBackToBack(s);

        const TraceReader pc(s.series, s.clock, TimeMode::Pc);
        const TraceReader dev(s.series, s.clock, TimeMode::Device);

        QCOMPARE(pc.size(), 4);
        QCOMPARE(pc.epochAt(0), 0u);
        QCOMPARE(pc.epochAt(1), 0u);
        QCOMPARE(pc.epochAt(2), 1u);
        QCOMPARE(pc.epochAt(3), 1u);
        QCOMPARE(dev.epochAt(1), 0u);
        QCOMPARE(dev.epochAt(2), 1u);

        /* У каждой эпохи свой сдвиг: время устройства началось заново, а ось идёт дальше. */
        QCOMPARE(s.series.devAt(2), TimeUs(0));
        QCOMPARE(pc.timeAt(2), kT0 + 115 * kMs);
        QCOMPARE(dev.timeAt(1), kT0 + 100 * kMs);
        QCOMPARE(dev.timeAt(2), kT0 + 110 * kMs);
        QCOMPARE(dev.timeAt(3), kT0 + 120 * kMs);
    }

    void epochFollowsLateRestartDetection()
    {
        Source s;

        /* Устройство прожило 3 с, 10 с пакеты терялись, за это время оно перезапустилось. */
        s.tick = 2000;
        s.send(1);
        s.stream(1, 100);

        s.pc += 10 * kSec;
        s.tick = 5000;
        s.send(1);
        QCOMPARE(s.clock.restarts(), 0u); // одного пакета мало

        const int suspect = s.series.size() - 1;

        s.stream(1, 150);
        QCOMPARE(s.clock.restarts(), 1u);

        /* Отсчёт, принятый до подтверждения перезапуска, задним числом оказался в новой эпохе. */
        const TraceReader reader(s.series, s.clock, TimeMode::Device);

        QCOMPARE(reader.epochAt(0), 0u);
        QCOMPARE(reader.epochAt(suspect), 1u);
        QCOMPARE(reader.timeAt(suspect), kT0 + 11 * kSec);

        const QVector<AxisSpan> spans = axisSpans(s.clock, TimeMode::Device, s.clock.lastPc(), kHold);
        qint64 value = 0;

        QVERIFY(valueAtTime(reader, spans, kT0 + kSec, value));
        QVERIFY(!valueAtTime(reader, spans, kT0 + 5 * kSec, value));
        QVERIFY(valueAtTime(reader, spans, kT0 + 11 * kSec, value));
    }

    void lowerBoundFindsFirstSampleNotBefore()
    {
        Source s;

        fillLagged(s);

        const TraceReader pc(s.series, s.clock, TimeMode::Pc);
        const TraceReader dev(s.series, s.clock, TimeMode::Device);

        QCOMPARE(pc.lowerBound(kT0 - 1), 0);
        QCOMPARE(pc.lowerBound(kT0), 0);
        QCOMPARE(pc.lowerBound(kT0 + 1), 1);
        QCOMPARE(pc.lowerBound(kT0 + 130 * kMs), 1);
        QCOMPARE(pc.lowerBound(kT0 + 130 * kMs + 1), 2);
        QCOMPARE(pc.lowerBound(kT0 + 200 * kMs), 2);
        QCOMPARE(pc.lowerBound(kT0 + 200 * kMs + 1), 3);

        /* Тот же момент в другом режиме попадает между другими отсчётами. */
        QCOMPARE(pc.lowerBound(kT0 + 110 * kMs), 1);
        QCOMPARE(dev.lowerBound(kT0 + 110 * kMs), 2);
        QCOMPARE(dev.lowerBound(kT0 + 100 * kMs), 1);
    }

    void valueHoldsUntilNextSample()
    {
        Source s;

        fillSteady(s);

        /* Последнее значение держится до конца приёма, а не до края окна. */
        for (const TimeMode mode : kBothModes) {
            QCOMPARE(runs(s, mode, -1000, 1000), QStringLiteral("0..100=1; 100..300=2; 300..500=3"));
        }
    }

    void runsAreSeparateRecords()
    {
        Source s;

        fillSteady(s);

        const TraceReader reader(s.series, s.clock, TimeMode::Pc);
        const QVector<AxisSpan> spans = axisSpans(s.clock, TimeMode::Pc, s.clock.lastPc(), kHold);
        QVector<TraceRun> out(5); // прежнее содержимое должно исчезнуть

        collectRuns(reader, spans, kT0 - kSec, kT0 + kSec, kMs, out);

        QCOMPARE(out.size(), 3);
        QCOMPARE(out[1].start, kT0 + 100 * kMs);
        QCOMPARE(out[1].end, kT0 + 300 * kMs);
        QCOMPARE(out[1].min, qint64(2));
        QCOMPARE(out[1].max, qint64(2));
        QCOMPARE(out[1].first, qint64(2));
        QCOMPARE(out[1].last, qint64(2));
        QCOMPARE(out[1].samples, 1);
    }

    void runsDependOnTimeMode()
    {
        Source s;

        fillLagged(s);

        QCOMPARE(runs(s, TimeMode::Pc, -1000, 1000), QStringLiteral("0..130=1; 130..200=2; 200..320=3"));
        QCOMPARE(runs(s, TimeMode::Device, -1000, 1000), QStringLiteral("0..100=1; 100..200=2; 200..300=3"));
    }

    void shortRunsAreMergedIntoDenseRun()
    {
        Source s;

        fillBursty(s);

        for (const TimeMode mode : kBothModes) {
            /* Пиксель - 10 мс: пачка сливается, а одиночный короткий отрезок остаётся обычным. */
            QCOMPARE(runs(s, mode, -1000, 1000, 10 * kMs),
                     QStringLiteral("0..101=0; 101..106=5>7[2..9]x5; 106..207=1; 207..208=8; 208..308=6"));

            /* Пиксель - 1 мс: отрезок длиной ровно в пиксель уже не короткий. */
            QCOMPARE(runs(s, mode, -1000, 1000, kMs),
                     QStringLiteral("0..101=0; 101..102=5; 102..103=2; 103..104=9; 104..105=4; 105..106=7; "
                                    "106..207=1; 207..208=8; 208..308=6"));
        }
    }

    void denseRunDoesNotCrossEpochs()
    {
        Source s;

        fillRestartedBackToBack(s);

        /* По времени устройства короткие отрезки двух эпох стоят вплотную, но склеивать их нельзя. */
        QCOMPARE(runs(s, TimeMode::Device, -1000, 1000, 20 * kMs),
                 QStringLiteral("0..100=1; 100..110=2; 110..120=5; 120..220=6"));

        /* По времени ПК между ними ещё и зазор, в котором значение неизвестно. */
        QCOMPARE(runs(s, TimeMode::Pc, -1000, 1000, 20 * kMs),
                 QStringLiteral("0..100=1; 100..110=2; 115..120=5; 120..220=6"));
    }

    void runsAreClippedByWindow()
    {
        Source s;

        fillSteady(s);

        for (const TimeMode mode : kBothModes) {
            QCOMPARE(runs(s, mode, 50, 350), QStringLiteral("50..100=1; 100..300=2; 300..350=3"));
            QCOMPARE(runs(s, mode, 150, 250), QStringLiteral("150..250=2"));

            /* Соседи, которые окна только касаются, в него не попадают. */
            QCOMPARE(runs(s, mode, 100, 300), QStringLiteral("100..300=2"));
            QCOMPARE(runs(s, mode, 499, 1500), QStringLiteral("499..500=3"));

            /* Вырожденное окно. */
            QCOMPARE(runs(s, mode, 200, 200), QString());
            QCOMPARE(runs(s, mode, 300, 200), QString());
        }
    }

    void clippingDoesNotMakeRunShort()
    {
        Source s;

        fillSteady(s);

        /* В окне от каждого отрезка осталось по 5 мс при пикселе 10 мс, но сами они длинные. */
        QCOMPARE(runs(s, TimeMode::Pc, 295, 305, 10 * kMs), QStringLiteral("295..300=2; 300..305=3"));
    }

    void denseRunIsClippedByWindow()
    {
        Source s;

        fillBursty(s);

        /* В плотный отрезок входят только отсчёты, задевающие окно. */
        QCOMPARE(runs(s, TimeMode::Pc, 103, 105, 10 * kMs), QStringLiteral("103..105=9>4[4..9]x2"));
        QCOMPARE(runs(s, TimeMode::Pc, 102.5, 104.5, 10 * kMs), QStringLiteral("102.500..104.500=2>4[2..9]x3"));
        QCOMPARE(runs(s, TimeMode::Pc, 50, 103, 10 * kMs), QStringLiteral("50..101=0; 101..103=5>2[2..5]x2"));
    }

    void valueBreaksAtRestart()
    {
        Source s;

        fillRestarted(s);
        QCOMPARE(s.clock.restarts(), 1u);
        QCOMPARE(s.series.size(), 4);

        for (const TimeMode mode : kBothModes) {
            /* Значение до и после перезапуска одно и то же, но между эпохами оно неизвестно. */
            QCOMPARE(runs(s, mode, -1000, 5000), QStringLiteral("0..510=1; 510..1000=2; 1900..2010=2; 2010..2100=8"));
            QCOMPARE(runs(s, mode, 900, 2000), QStringLiteral("900..1000=2; 1900..2000=2"));
            QCOMPARE(runs(s, mode, 1200, 1800), QString());

            const TraceReader reader(s.series, s.clock, mode);
            const QVector<AxisSpan> spans = axisSpans(s.clock, mode, s.clock.lastPc(), kHold);
            qint64 value = 0;
            int index = -1;

            QVERIFY(valueAtTime(reader, spans, kT0 + 1000 * kMs, value, &index));
            QCOMPARE(value, qint64(2));
            QCOMPARE(index, 1);

            QVERIFY(!valueAtTime(reader, spans, kT0 + 1000 * kMs + 1, value));
            QVERIFY(!valueAtTime(reader, spans, kT0 + 1500 * kMs, value));
            QVERIFY(!valueAtTime(reader, spans, kT0 + 1900 * kMs - 1, value));

            QVERIFY(valueAtTime(reader, spans, kT0 + 1900 * kMs, value, &index));
            QCOMPARE(value, qint64(2));
            QCOMPARE(index, 2);
        }
    }

    void valueHoldsAcrossReceptionGap()
    {
        Source s;

        /* Кабель вынули на 5 с: эпоха та же, приём разбит на два интервала. */
        s.send(1);
        s.stream(1, 20);
        s.advance(5000);
        s.send(1);
        s.stream(1, 10);
        s.stream(4, 10);

        QCOMPARE(s.clock.restarts(), 0u);
        QCOMPARE(describe(axisSpans(s.clock, TimeMode::Pc, s.clock.lastPc(), kHold)),
                 QStringLiteral("0..200/0; 5200..5400/0"));

        for (const TimeMode mode : kBothModes) {
            /* Первый отсчёт после перерыва записан заново, но луч в перерыве не рвётся. */
            QCOMPARE(runs(s, mode, -1000, 10000), QStringLiteral("0..5200=1; 5200..5310=1; 5310..5400=4"));
            QCOMPARE(runs(s, mode, 1000, 4000), QStringLiteral("1000..4000=1"));

            const TraceReader reader(s.series, s.clock, mode);
            const QVector<AxisSpan> spans = axisSpans(s.clock, mode, s.clock.lastPc(), kHold);
            qint64 value = 0;
            int index = -1;

            QVERIFY(valueAtTime(reader, spans, kT0 + 3000 * kMs, value, &index));
            QCOMPARE(value, qint64(1));
            QCOMPARE(index, 0);
        }
    }

    void lastValueHoldsUntilEndOfEpochReception()
    {
        Source s;

        /* После перерыва идут только пакеты без сигнала: значение держится до последнего из них. */
        s.send(1);
        s.stream(1, 20);
        s.advance(5000);
        s.idle();
        s.idleStream(10);

        QCOMPARE(s.series.size(), 1);
        QCOMPARE(s.clock.segments().size(), 2);

        for (const TimeMode mode : kBothModes) {
            QCOMPARE(runs(s, mode, -1000, 10000), QStringLiteral("0..5300=1"));
        }
    }

    void liveDeviceValueIsExtendedToNow()
    {
        Source s;

        fillSteady(s);

        for (const TimeMode mode : kBothModes) {
            QCOMPARE(runs(s, mode, -1000, 5000, kMs, 200 * kMs), QStringLiteral("0..100=1; 100..300=2; 300..700=3"));
            QCOMPARE(runs(s, mode, 600, 5000, kMs, 200 * kMs), QStringLiteral("600..700=3"));

            const TraceReader reader(s.series, s.clock, mode);
            const TimeUs now = s.clock.lastPc() + 200 * kMs;
            const QVector<AxisSpan> spans = axisSpans(s.clock, mode, now, kHold);
            qint64 value = 0;

            QVERIFY(valueAtTime(reader, spans, now, value));
            QCOMPARE(value, qint64(3));
            QVERIFY(!valueAtTime(reader, spans, now + 1, value));
        }

        /* Задержка приёма последнего пакета сдвигает "сейчас" только на оси времени ПК. */
        Source lagged;

        fillLagged(lagged);
        QCOMPARE(runs(lagged, TimeMode::Pc, 150, 5000, kMs, 50 * kMs), QStringLiteral("150..200=2; 200..370=3"));
        QCOMPARE(runs(lagged, TimeMode::Device, 150, 5000, kMs, 50 * kMs), QStringLiteral("150..200=2; 200..350=3"));
    }

    void silentDeviceValueEndsAtLastPacket()
    {
        Source s;

        fillSteady(s);

        for (const TimeMode mode : kBothModes) {
            QCOMPARE(runs(s, mode, -1000, 5000, kMs, 2 * kSec), QStringLiteral("0..100=1; 100..300=2; 300..500=3"));

            const TraceReader reader(s.series, s.clock, mode);
            const TimeUs now = s.clock.lastPc() + 2 * kSec;
            const QVector<AxisSpan> spans = axisSpans(s.clock, mode, now, kHold);
            qint64 value = 0;

            QVERIFY(valueAtTime(reader, spans, kT0 + 500 * kMs, value));
            QVERIFY(!valueAtTime(reader, spans, kT0 + 600 * kMs, value));
            QVERIFY(!valueAtTime(reader, spans, now, value));
        }
    }

    void valueAtTimeOnBoundaries()
    {
        Source s;

        fillSteady(s);

        for (const TimeMode mode : kBothModes) {
            const TraceReader reader(s.series, s.clock, mode);
            const QVector<AxisSpan> spans = axisSpans(s.clock, mode, s.clock.lastPc(), kHold);
            qint64 value = -1;
            int index = -1;

            /* До первого отсчёта значение неизвестно, выходные параметры не трогаются. */
            QVERIFY(!valueAtTime(reader, spans, kT0 - 1, value, &index));
            QCOMPARE(value, qint64(-1));
            QCOMPARE(index, -1);

            QVERIFY(valueAtTime(reader, spans, kT0, value, &index));
            QCOMPARE(value, qint64(1));
            QCOMPARE(index, 0);

            /* Смена значения: до отсчёта - прежнее, на отсчёте - уже новое. */
            QVERIFY(valueAtTime(reader, spans, kT0 + 100 * kMs - 1, value, &index));
            QCOMPARE(value, qint64(1));
            QCOMPARE(index, 0);

            QVERIFY(valueAtTime(reader, spans, kT0 + 100 * kMs, value, &index));
            QCOMPARE(value, qint64(2));
            QCOMPARE(index, 1);

            /* Конец приёма: на самой границе значение ещё известно, сразу за ней - нет. */
            QVERIFY(valueAtTime(reader, spans, kT0 + 500 * kMs, value, &index));
            QCOMPARE(value, qint64(3));
            QCOMPARE(index, 2);

            QVERIFY(!valueAtTime(reader, spans, kT0 + 500 * kMs + 1, value, &index));
            QCOMPARE(index, 2);

            /* Номер отсчёта не обязателен. */
            QVERIFY(valueAtTime(reader, spans, kT0 + 200 * kMs, value));
            QCOMPARE(value, qint64(2));
        }
    }

    void valueAtTimeDependsOnTimeMode()
    {
        Source s;

        fillLagged(s);

        const TraceReader pc(s.series, s.clock, TimeMode::Pc);
        const TraceReader dev(s.series, s.clock, TimeMode::Device);
        const QVector<AxisSpan> pcSpans = axisSpans(s.clock, TimeMode::Pc, s.clock.lastPc(), kHold);
        const QVector<AxisSpan> devSpans = axisSpans(s.clock, TimeMode::Device, s.clock.lastPc(), kHold);
        qint64 value = 0;

        QVERIFY(valueAtTime(pc, pcSpans, kT0 + 100 * kMs, value));
        QCOMPARE(value, qint64(1));
        QVERIFY(valueAtTime(dev, devSpans, kT0 + 100 * kMs, value));
        QCOMPARE(value, qint64(2));

        /* Приём по времени устройства кончился раньше, чем по времени ПК. */
        QVERIFY(valueAtTime(pc, pcSpans, kT0 + 310 * kMs, value));
        QCOMPARE(value, qint64(3));
        QVERIFY(!valueAtTime(dev, devSpans, kT0 + 310 * kMs, value));
    }

    void nearestEdgeSnapsWithinDistance()
    {
        Source s;

        fillSteady(s);

        for (const TimeMode mode : kBothModes) {
            const TraceReader reader(s.series, s.clock, mode);
            TimeUs edge = -1;

            /* Смена значения слева и справа от курсора. */
            QVERIFY(nearestEdge(reader, kT0 + 110 * kMs, 20 * kMs, edge));
            QCOMPARE(edge, kT0 + 100 * kMs);
            QVERIFY(nearestEdge(reader, kT0 + 290 * kMs, 20 * kMs, edge));
            QCOMPARE(edge, kT0 + 300 * kMs);

            /* Из двух соседних выбирается ближайшая. */
            QVERIFY(nearestEdge(reader, kT0 + 180 * kMs, kSec, edge));
            QCOMPARE(edge, kT0 + 100 * kMs);
            QVERIFY(nearestEdge(reader, kT0 + 220 * kMs, kSec, edge));
            QCOMPARE(edge, kT0 + 300 * kMs);

            /* Ровно на предельном расстоянии - ещё примагничивается, дальше - нет. */
            QVERIFY(nearestEdge(reader, kT0 + 90 * kMs, 10 * kMs, edge));
            QCOMPARE(edge, kT0 + 100 * kMs);

            edge = -1;
            QVERIFY(!nearestEdge(reader, kT0 + 90 * kMs - 1, 10 * kMs, edge));
            QVERIFY(!nearestEdge(reader, kT0 + 200 * kMs, 20 * kMs, edge));
            QCOMPARE(edge, TimeUs(-1));

            /* Курсор на самой смене, до первого отсчёта и после последнего. */
            QVERIFY(nearestEdge(reader, kT0 + 300 * kMs, 0, edge));
            QCOMPARE(edge, kT0 + 300 * kMs);
            QVERIFY(nearestEdge(reader, kT0 - 5 * kMs, 10 * kMs, edge));
            QCOMPARE(edge, kT0);
            QVERIFY(nearestEdge(reader, kT0 + 450 * kMs, 200 * kMs, edge));
            QCOMPARE(edge, kT0 + 300 * kMs);
            QVERIFY(!nearestEdge(reader, kT0 - 50 * kMs, 10 * kMs, edge));
        }
    }

    void nearestEdgeDependsOnTimeMode()
    {
        Source s;

        fillLagged(s);

        const TraceReader pc(s.series, s.clock, TimeMode::Pc);
        const TraceReader dev(s.series, s.clock, TimeMode::Device);
        TimeUs edge = 0;

        QVERIFY(nearestEdge(dev, kT0 + 105 * kMs, 10 * kMs, edge));
        QCOMPARE(edge, kT0 + 100 * kMs);
        QVERIFY(!nearestEdge(pc, kT0 + 105 * kMs, 10 * kMs, edge));
        QVERIFY(nearestEdge(pc, kT0 + 125 * kMs, 10 * kMs, edge));
        QCOMPARE(edge, kT0 + 130 * kMs);
    }

    void emptySeriesGivesNothing()
    {
        Source s;

        /* Устройство работает, но сигнал ни разу не пришёл. */
        s.idle();
        s.idleStream(20);

        for (const TimeMode mode : kBothModes) {
            const TraceReader reader(s.series, s.clock, mode);
            const QVector<AxisSpan> spans = axisSpans(s.clock, mode, s.clock.lastPc(), kHold);
            QVector<TraceRun> out(3);
            qint64 value = -1;
            int index = -1;
            TimeUs edge = -1;

            QCOMPARE(spans.size(), 1);
            QCOMPARE(reader.size(), 0);
            QCOMPARE(reader.lowerBound(kT0), 0);

            collectRuns(reader, spans, kT0 - kSec, kT0 + kSec, kMs, out);
            QVERIFY(out.isEmpty());

            QVERIFY(!valueAtTime(reader, spans, kT0 + 100 * kMs, value, &index));
            QCOMPARE(value, qint64(-1));
            QCOMPARE(index, -1);

            QVERIFY(!nearestEdge(reader, kT0 + 100 * kMs, kSec, edge));
            QCOMPARE(edge, TimeUs(-1));
        }
    }

    void windowBeforeFirstSampleIsEmpty()
    {
        Source s;

        fillSteady(s);

        for (const TimeMode mode : kBothModes) {
            QCOMPARE(runs(s, mode, -2000, -1000), QString());

            /* Окно кончается ровно на первом отсчёте: правая граница в окно не входит. */
            QCOMPARE(runs(s, mode, -1000, 0), QString());
            QCOMPARE(runs(s, mode, -1000, 1), QStringLiteral("0..1=1"));
        }
    }

    void windowAfterEndOfReceptionIsEmpty()
    {
        Source s;

        fillSteady(s);

        for (const TimeMode mode : kBothModes) {
            QCOMPARE(runs(s, mode, 500, 1500), QString());
            QCOMPARE(runs(s, mode, 600, 1600), QString());
            QCOMPARE(runs(s, mode, 10000, 20000), QString());
        }
    }

    void sampleWithoutSpanIsSkipped()
    {
        Source s;

        fillSteady(s);

        /* Интервалов приёма нет вовсе: последнему отсчёту эпохи держаться не до чего. */
        const QVector<AxisSpan> none = axisSpans(DeviceClock(), TimeMode::Pc, kT0, kHold);
        const TraceReader reader(s.series, s.clock, TimeMode::Pc);
        QVector<TraceRun> out;
        qint64 value = 0;

        collectRuns(reader, none, kT0 - kSec, kT0 + kSec, kMs, out);
        QCOMPARE(describe(out), QStringLiteral("0..100=1; 100..300=2"));

        QVERIFY(valueAtTime(reader, none, kT0 + 200 * kMs, value));
        QVERIFY(!valueAtTime(reader, none, kT0 + 400 * kMs, value));
    }

    void windowInsideLongHistory()
    {
        Source s;

        /* 50 тысяч отсчётов через 10 мс, значение равно номеру отсчёта. */
        const int count = 50000;

        s.send(0);

        for (int i = 1; i < count; i++) {
            s.advance(10);
            s.send(i);
        }

        QCOMPARE(s.series.size(), count);

        for (const TimeMode mode : kBothModes) {
            QCOMPARE(runs(s, mode, 250000, 250025),
                     QStringLiteral("250000..250010=25000; 250010..250020=25001; 250020..250025=25002"));
            QCOMPARE(runs(s, mode, 250005, 250025, kSec), QStringLiteral("250005..250025=25000>25002[25000..25002]x3"));

            /* Самый край истории: последний отсчёт пришёл с последним пакетом и длины не имеет. */
            QCOMPARE(runs(s, mode, 499975, 600000), QStringLiteral("499975..499980=49997; 499980..499990=49998"));

            const TraceReader reader(s.series, s.clock, mode);
            const QVector<AxisSpan> spans = axisSpans(s.clock, mode, s.clock.lastPc(), kHold);
            qint64 value = 0;
            int index = -1;
            TimeUs edge = 0;

            QCOMPARE(reader.lowerBound(kT0 + 250015 * kMs), 25002);

            QVERIFY(valueAtTime(reader, spans, kT0 + 250015 * kMs, value, &index));
            QCOMPARE(value, qint64(25001));
            QCOMPARE(index, 25001);

            QVERIFY(valueAtTime(reader, spans, kT0 + 499990 * kMs, value, &index));
            QCOMPARE(index, count - 1);

            QVERIFY(nearestEdge(reader, kT0 + 250014 * kMs, 5 * kMs, edge));
            QCOMPARE(edge, kT0 + 250010 * kMs);
        }
    }

    void denseRunsAreBoundedInLength()
    {
        Source s;

        /* 10 с сигнала, меняющегося каждые 10 мс: при пикселе 100 мс на экране сплошная "щётка". */
        fillChanging(s, 1001, 10);
        QCOMPARE(s.series.size(), 1001);

        const TimeUs minRun = 100 * kMs;

        for (const TimeMode mode : kBothModes) {
            const TraceReader reader(s.series, s.clock, mode);
            const QVector<AxisSpan> spans = axisSpans(s.clock, mode, s.clock.lastPc(), kHold);

            /* Окно на всю историю: не один плотный отрезок на всё окно, а череда отрезков с пиксель. */
            TimeUs from = kT0 - kSec;
            TimeUs to = kT0 + 20 * kSec;
            QVector<TraceRun> out = collect(s, mode, from, to, minRun);

            QVERIFY2(out.size() >= 95 && out.size() <= 105, qPrintable(QString::number(out.size())));
            QVERIFY2(runsDefect(out, from, to).isEmpty(), qPrintable(runsDefect(out, from, to)));
            QVERIFY2(lengthDefect(out, minRun).isEmpty(), qPrintable(lengthDefect(out, minRun)));
            QVERIFY2(gapDefect(out).isEmpty(), qPrintable(gapDefect(out)));
            QCOMPARE(out.first().start, kT0);
            QCOMPARE(out.last().end, kT0 + 10 * kSec);

            /* Последний отсчёт пришёл с последним пакетом и длины не имеет, остальные учтены все. */
            QCOMPARE(samplesInWindow(reader, spans, from, to), 1000);
            QCOMPARE(totalSamples(out), 1000);

            /* Окно внутри истории, края не совпадают ни с отсчётами, ни с границами отрезков. */
            from = kT0 + 1234 * kMs + 500;
            to = kT0 + 8765 * kMs + 500;
            out = collect(s, mode, from, to, minRun);

            QVERIFY2(out.size() >= 70 && out.size() <= 80, qPrintable(QString::number(out.size())));
            QVERIFY2(runsDefect(out, from, to).isEmpty(), qPrintable(runsDefect(out, from, to)));
            QVERIFY2(lengthDefect(out, minRun).isEmpty(), qPrintable(lengthDefect(out, minRun)));
            QVERIFY2(gapDefect(out).isEmpty(), qPrintable(gapDefect(out)));
            QCOMPARE(out.first().start, from);
            QCOMPARE(out.last().end, to);
            QCOMPARE(samplesInWindow(reader, spans, from, to), 754);
            QCOMPARE(totalSamples(out), 754);
        }
    }

    void denseRunsGiveEnvelope()
    {
        Source s;

        /* Пила 0..9 с шагом 10 мс: в каждые 200 мс укладывается два её периода. */
        fillChanging(s, 1001, 10, 10);
        QCOMPARE(s.series.size(), 1001);

        const TimeUs minRun = 200 * kMs;

        for (const TimeMode mode : kBothModes) {
            const TraceReader reader(s.series, s.clock, mode);

            /* Окно на всю историю и окно, начинающееся посреди зуба пилы. */
            const TimeUs windows[][2] = {{kT0 - kSec, kT0 + 20 * kSec}, {kT0 + 35 * kMs, kT0 + 9500 * kMs}};

            for (const auto &window : windows) {
                const QVector<TraceRun> out = collect(s, mode, window[0], window[1], minRun);

                QVERIFY2(out.size() >= 45 && out.size() <= 55, qPrintable(QString::number(out.size())));
                QVERIFY2(runsDefect(out, window[0], window[1]).isEmpty(),
                         qPrintable(runsDefect(out, window[0], window[1])));
                QVERIFY2(lengthDefect(out, minRun).isEmpty(), qPrintable(lengthDefect(out, minRun)));
                QVERIFY2(gapDefect(out).isEmpty(), qPrintable(gapDefect(out)));

                for (int i = 1; i + 1 < out.size(); i++) {
                    const TraceRun &r = out[i];

                    /* Каждый внутренний отрезок показывает полный размах пилы, а не её случайный кусок. */
                    QVERIFY2(r.min == 0 && r.max == 9, qPrintable(describeOne(out, i)));
                    QVERIFY2(r.samples >= 20, qPrintable(describeOne(out, i)));

                    /* Крайние значения - те, что действуют в начале отрезка и перед его концом. */
                    QVERIFY2(r.first == reader.valueAt(reader.lowerBound(r.start)), qPrintable(describeOne(out, i)));
                    QVERIFY2(r.last == reader.valueAt(reader.lowerBound(r.end) - 1), qPrintable(describeOne(out, i)));
                }
            }
        }
    }

    void crowdedPixelIsNotReadWhole()
    {
        Source s;

        /* 200 с отсчётов через 1 мс: в пиксель длиной 1 с их попадает тысяча, читается kDenseScan. */
        const int count = 200000;
        const TimeUs minRun = kSec;

        fillChanging(s, count, 1);
        QCOMPARE(s.series.size(), count);
        QVERIFY(minRun / kMs > 2 * kDenseScan);

        for (const TimeMode mode : kBothModes) {
            const TraceReader reader(s.series, s.clock, mode);
            const QVector<AxisSpan> spans = axisSpans(s.clock, mode, s.clock.lastPc(), kHold);
            const TimeUs from = kT0 - kSec;
            const TimeUs to = kT0 + 300 * kSec;
            QVector<TraceRun> out;

            collectRuns(reader, spans, from, to, minRun, out);

            QVERIFY2(out.size() >= 198 && out.size() <= 202, qPrintable(QString::number(out.size())));
            QVERIFY2(runsDefect(out, from, to).isEmpty(), qPrintable(runsDefect(out, from, to)));
            QVERIFY2(lengthDefect(out, minRun).isEmpty(), qPrintable(lengthDefect(out, minRun)));
            QVERIFY2(gapDefect(out).isEmpty(), qPrintable(gapDefect(out)));
            QCOMPARE(out.first().start, kT0);
            QCOMPARE(out.last().end, kT0 + (count - 1) * kMs);

            /* Пропущенные отсчёты в samples учтены: в сумме получается всё, что есть в окне. */
            QCOMPARE(samplesInWindow(reader, spans, from, to), count - 1);
            QCOMPARE(totalSamples(out), count - 1);

            for (int i = 1; i + 1 < out.size(); i++) {
                const TraceRun &r = out[i];

                QVERIFY2(r.samples >= 990 && r.samples <= 1010, qPrintable(describeOne(out, i)));

                /* Первый и последний отсчёты пикселя читаются всегда, пропускается только середина. */
                QVERIFY2(r.first == reader.valueAt(reader.lowerBound(r.start)), qPrintable(describeOne(out, i)));
                QVERIFY2(r.last == reader.valueAt(reader.lowerBound(r.end) - 1), qPrintable(describeOne(out, i)));

                /* Значение растёт, поэтому края огибающей - как раз эти два отсчёта. */
                QVERIFY2(r.min == r.first && r.max == r.last, qPrintable(describeOne(out, i)));
            }

            /* Пропуск касается только отрезков: значение в точке по-прежнему точное. */
            qint64 value = 0;
            int index = -1;

            QVERIFY(valueAtTime(reader, spans, kT0 + 123456 * kMs + 500, value, &index));
            QCOMPARE(value, qint64(123456));
            QCOMPARE(index, 123456);
        }
    }

    void skippedSamplesStayInsideWindow()
    {
        Source s;

        /* 3 с отсчётов через 1 мс, пиксель - 1 с. */
        fillChanging(s, 3000, 1);

        for (const TimeMode mode : kBothModes) {
            const TraceReader reader(s.series, s.clock, mode);
            const QVector<AxisSpan> spans = axisSpans(s.clock, mode, s.clock.lastPc(), kHold);

            /* Окно кончается посреди третьего пикселя: отсчёты за краем окна в отрезок не входят. */
            TimeUs from = kT0;
            TimeUs to = kT0 + 2500 * kMs;
            QVector<TraceRun> out = collect(s, mode, from, to, kSec);

            QCOMPARE(samplesInWindow(reader, spans, from, to), 2500);
            QCOMPARE(int(out.size()), 3);
            QCOMPARE(out[2].start, kT0 + 2000 * kMs);
            QCOMPARE(out[2].end, to);
            QCOMPARE(totalSamples(out), 2500);
            QCOMPARE(out[2].samples, 500);
            QCOMPARE(out[2].last, qint64(2499));

            /* То же, когда всё окно меньше пикселя. */
            from = kT0 + 100 * kMs;
            to = kT0 + 600 * kMs;
            out = collect(s, mode, from, to, kSec);

            QCOMPARE(int(out.size()), 1);
            QCOMPARE(out[0].start, from);
            QCOMPARE(out[0].end, to);
            QCOMPARE(out[0].samples, 500);
            QCOMPARE(out[0].first, qint64(100));
            QCOMPARE(out[0].last, qint64(599));
        }
    }

    void skipDoesNotCrossEpochs()
    {
        Source s;

        /* Полсекунды отсчётов через 1 мс, перезапуск на 900 мс, ещё полсекунды таких же. */
        fillChanging(s, 501, 1);

        s.pc += 900 * kMs;
        s.tick = 3;
        s.send(1000);

        for (int i = 1; i <= 500; i++) {
            s.advance(1);
            s.send(1000 + i);
        }

        QCOMPARE(s.clock.restarts(), 1u);
        QCOMPARE(s.series.size(), 1002);

        const TimeUs oldEnd = kT0 + 500 * kMs;
        const TimeUs restart = kT0 + 1400 * kMs;
        const TimeUs newEnd = kT0 + 1900 * kMs;
        const TimeUs from = kT0 - kSec;
        const TimeUs to = kT0 + 10 * kSec;

        /*
         * Граница пикселя, до которой перескакивает обход, попадает то внутрь
         * старой эпохи, то в разрыв между эпохами, то внутрь новой, то за конец
         * истории.
         */
        const TimeUs pixels[] = {300 * kMs, 800 * kMs, 1600 * kMs, 5 * kSec};

        for (const TimeMode mode : kBothModes) {
            for (const TimeUs minRun : pixels) {
                const QVector<TraceRun> out = collect(s, mode, from, to, minRun);
                const QByteArray all = describe(out).toUtf8();
                int oldSamples = 0;
                int newSamples = 0;
                int startsAtRestart = 0;
                int endsAtOldEnd = 0;

                QVERIFY2(runsDefect(out, from, to).isEmpty(), qPrintable(runsDefect(out, from, to)));
                QVERIFY2(!out.isEmpty(), all.constData());

                for (const TraceRun &r : out) {
                    /* Отрезок целиком в одной эпохе: ни временем, ни значениями в соседнюю не заходит. */
                    if (r.end <= oldEnd) {
                        QVERIFY2(r.min >= 0 && r.max <= 500, all.constData());
                        oldSamples += r.samples;
                    } else {
                        QVERIFY2(r.start >= restart, all.constData());
                        QVERIFY2(r.min >= 1000 && r.max <= 1500, all.constData());
                        newSamples += r.samples;
                    }

                    startsAtRestart += (r.start == restart) ? 1 : 0;
                    endsAtOldEnd += (r.end == oldEnd) ? 1 : 0;
                }

                /* Старая эпоха дотянута до конца своего приёма, новая начата заново с первого отсчёта. */
                QVERIFY2(endsAtOldEnd == 1 && startsAtRestart == 1, all.constData());
                QVERIFY2(out.first().start == kT0 && out.last().end == newEnd, all.constData());

                /* Последний отсчёт каждой эпохи длины не имеет, остальные учтены. */
                QVERIFY2(oldSamples == 500 && newSamples == 500, all.constData());
            }
        }
    }

    void segmentHintDoesNotChangeAnswers()
    {
        Source s;

        fillThreeSegments(s);
        QCOMPARE(int(s.clock.segments().size()), 3);
        QCOMPARE(s.clock.restarts(), 1u);
        QCOMPARE(s.series.size(), 43);

        const int size = s.series.size();

        for (const TimeMode mode : kBothModes) {
            const TraceReader reader(s.series, s.clock, mode);

            /* С начала, с конца, из середины, снова с начала; потом по обе стороны от границ сегментов. */
            const int order[] = {0, size - 1, size / 2, 0, 1, size - 1, size - 2, 25, 20, 21, 20, 31, 32, 31, 42, 0};
            bool epochFirst = false;

            for (const int i : order) {
                const QString defect = hintDefect(reader, s, mode, i, epochFirst);

                QVERIFY2(defect.isEmpty(), qPrintable(defect));
                epochFirst = !epochFirst;
            }

            /* Долгий беспорядочный обход. */
            quint32 seed = 12345;

            for (int step = 0; step < 2000; step++) {
                seed = seed * 1664525u + 1013904223u;

                const int i = static_cast<int>((seed >> 8) % static_cast<quint32>(size));
                const QString defect = hintDefect(reader, s, mode, i, (seed >> 4) % 2 == 0);

                QVERIFY2(defect.isEmpty(), qPrintable(defect));
            }

            QVERIFY2(hintDefectAll(reader, s, mode).isEmpty(), qPrintable(hintDefectAll(reader, s, mode)));

            /* И сами ответы - те, что положены сегментам. */
            QCOMPARE(reader.epochAt(0), 0u);
            QCOMPARE(reader.epochAt(42), 1u);
            QCOMPARE(reader.epochAt(21), 0u);
            QCOMPARE(reader.epochAt(32), 1u);
            QCOMPARE(reader.epochAt(31), 0u);
            QCOMPARE(reader.timeAt(42), kT0 + 6300 * kMs);
            QCOMPARE(reader.timeAt(0), kT0);
            QCOMPARE(reader.timeAt(32), kT0 + 6200 * kMs);
            QCOMPARE(reader.timeAt(21), kT0 + 5200 * kMs);
            QCOMPARE(reader.timeAt(20), kT0 + 200 * kMs);

            /* Поиск прыгает по всей истории - тот же reader после него отвечает так же. */
            QCOMPARE(reader.lowerBound(kT0 + 5200 * kMs), 21);
            QCOMPARE(reader.lowerBound(kT0 + 1), 1);
            QCOMPARE(reader.lowerBound(kT0 + 6300 * kMs), 42);
            QCOMPARE(reader.lowerBound(kT0 + 3000 * kMs), 21);
            QVERIFY2(hintDefectAll(reader, s, mode).isEmpty(), qPrintable(hintDefectAll(reader, s, mode)));
        }
    }

    void segmentHintFollowsNewSegments()
    {
        Source s;

        fillChanging(s, 21, 10);

        const TraceReader pc(s.series, s.clock, TimeMode::Pc);
        const TraceReader dev(s.series, s.clock, TimeMode::Device);

        /* Пока сегмент один, оба reader запомнили его. */
        QCOMPARE(int(s.clock.segments().size()), 1);
        QCOMPARE(pc.epochAt(20), 0u);
        QCOMPARE(dev.timeAt(20), kT0 + 200 * kMs);

        /* Перерыв приёма: у часов появился второй сегмент той же эпохи. */
        s.advance(5000);
        s.send(100);
        s.stream(101, 5);
        QCOMPARE(int(s.clock.segments().size()), 2);
        QCOMPARE(pc.size(), 23);
        QCOMPARE(dev.size(), 23);

        QCOMPARE(pc.epochAt(21), 0u);
        QCOMPARE(pc.timeAt(21), kT0 + 5200 * kMs);
        QCOMPARE(dev.timeAt(22), kT0 + 5210 * kMs);
        QCOMPARE(dev.timeAt(0), kT0);
        QCOMPARE(dev.timeAt(21), kT0 + 5200 * kMs);
        QVERIFY2(hintDefectAll(pc, s, TimeMode::Pc).isEmpty(), qPrintable(hintDefectAll(pc, s, TimeMode::Pc)));
        QVERIFY2(hintDefectAll(dev, s, TimeMode::Device).isEmpty(), qPrintable(hintDefectAll(dev, s, TimeMode::Device)));

        /* Перезапуск: третий сегмент, новая эпоха со своим сдвигом. Подсказка осталась на втором. */
        QCOMPARE(pc.epochAt(22), 0u);
        QCOMPARE(dev.epochAt(22), 0u);

        s.pc += 900 * kMs;
        s.tick = 3;
        s.send(200);
        s.stream(201, 5);
        QCOMPARE(int(s.clock.segments().size()), 3);
        QCOMPARE(pc.size(), 25);

        QCOMPARE(pc.epochAt(23), 1u);
        QCOMPARE(dev.epochAt(24), 1u);
        QCOMPARE(dev.timeAt(23), kT0 + 6150 * kMs);
        QCOMPARE(dev.timeAt(24), kT0 + 6160 * kMs);
        QCOMPARE(dev.epochAt(22), 0u);
        QCOMPARE(dev.timeAt(22), kT0 + 5210 * kMs);
        QCOMPARE(pc.epochAt(0), 0u);
        QVERIFY2(hintDefectAll(pc, s, TimeMode::Pc).isEmpty(), qPrintable(hintDefectAll(pc, s, TimeMode::Pc)));
        QVERIFY2(hintDefectAll(dev, s, TimeMode::Device).isEmpty(), qPrintable(hintDefectAll(dev, s, TimeMode::Device)));
    }

    void segmentHintSurvivesSegmentMerge()
    {
        Source s;

        fillChanging(s, 21, 10);

        const TraceReader pc(s.series, s.clock, TimeMode::Pc);
        const TraceReader dev(s.series, s.clock, TimeMode::Device);

        /*
         * Пакет задержался на ПК на 2 с: часы подозревают перезапуск и заводят
         * условный сегмент. Оба reader запоминают его.
         */
        s.advance(10);
        s.send(50, 2 * kSec);
        QCOMPARE(int(s.clock.segments().size()), 2);
        QCOMPARE(pc.timeAt(21), kT0 + 2210 * kMs);
        QCOMPARE(pc.epochAt(21), 0u);
        QCOMPARE(dev.epochAt(21), 0u);
        QVERIFY2(hintDefectAll(dev, s, TimeMode::Device).isEmpty(), qPrintable(hintDefectAll(dev, s, TimeMode::Device)));
        QCOMPARE(dev.epochAt(21), 0u);

        /* Следующий пакет пришёл вовремя: подозрение снято, условный сегмент исчез. */
        s.advance(2010);
        s.send(51);
        QCOMPARE(int(s.clock.segments().size()), 1);
        QCOMPARE(s.clock.restarts(), 0u);

        /* Запомненного сегмента больше нет - ответы должны остаться верными. */
        QCOMPARE(pc.epochAt(22), 0u);
        QCOMPARE(dev.epochAt(21), 0u);
        QCOMPARE(dev.timeAt(21), kT0 + 210 * kMs);
        QCOMPARE(dev.timeAt(22), kT0 + 2220 * kMs);
        QCOMPARE(pc.timeAt(21), kT0 + 2210 * kMs);
        QVERIFY2(hintDefectAll(pc, s, TimeMode::Pc).isEmpty(), qPrintable(hintDefectAll(pc, s, TimeMode::Pc)));
        QVERIFY2(hintDefectAll(dev, s, TimeMode::Device).isEmpty(), qPrintable(hintDefectAll(dev, s, TimeMode::Device)));
    }

    void overlappingEpochsDoNotBreakTraversal()
    {
        /* Редкие отсчёты (обычные отрезки) и частые (плотные отрезки и пропуск отсчётов). */
        const int variants[][2] = {{11, 10}, {300, 1}};

        for (const auto &variant : variants) {
            const int count = variant[0];
            const int stepMs = variant[1];
            Source s;

            fillRestartedOverlapping(s, count, stepMs);
            QCOMPARE(s.clock.restarts(), 1u);
            QCOMPARE(s.series.size(), 2 * count);

            /* Конец старой эпохи и начало новой на оси времени устройства. */
            const TimeUs oldLast = kT0 + ((count - 1) * stepMs + 30) * kMs;
            const TimeUs newFirst = oldLast - 20 * kMs;

            {
                const TraceReader pc(s.series, s.clock, TimeMode::Pc);
                const TraceReader dev(s.series, s.clock, TimeMode::Device);

                /* По времени ПК всё по порядку, по времени устройства на стыке шаг назад. */
                QVERIFY(pc.timeAt(count) > pc.timeAt(count - 1));
                QCOMPARE(dev.timeAt(count - 1), oldLast);
                QCOMPARE(dev.timeAt(count), newFirst);
                QCOMPARE(dev.timeAt(count + 1), newFirst + 30 * kMs);
                QCOMPARE(dev.epochAt(count - 1), 0u);
                QCOMPARE(dev.epochAt(count), 1u);
            }

            for (const TimeMode mode : kBothModes) {
                const TraceReader reader(s.series, s.clock, mode);
                const QVector<AxisSpan> spans = axisSpans(s.clock, mode, s.clock.lastPc(), kHold);
                const int size = reader.size();
                const TimeUs historyEnd = oldLast + (count * stepMs + 100) * kMs;
                QVector<TraceRun> out;

                /* Окна всех размеров, ползущие через стык, при разных размерах пикселя. */
                const TimeUs widths[] = {1, kMs, 5 * kMs, 20 * kMs, 100 * kMs, 2 * kSec};
                const TimeUs pixels[] = {0, kMs, 20 * kMs, 100 * kMs, kSec};

                for (TimeUs from = kT0 - 50 * kMs; from < historyEnd; from += 7300) {
                    for (const TimeUs width : widths) {
                        for (const TimeUs minRun : pixels) {
                            const TimeUs to = from + width;

                            collectRuns(reader, spans, from, to, minRun, out);

                            QString defect = runsDefect(out, from, to);

                            /* Значения двух эпох в один отрезок не попадают. */
                            for (int i = 0; i < out.size() && defect.isEmpty(); i++) {
                                if (out[i].min < 1000 && out[i].max >= 1000) {
                                    defect = QStringLiteral("two epochs in ") + describeOne(out, i);
                                }
                            }

                            if (!defect.isEmpty()) {
                                QFAIL(qPrintable(QStringLiteral("window %1..%2, pixel %3 us: %4")
                                                     .arg(ms(from), ms(to))
                                                     .arg(minRun)
                                                     .arg(defect)));
                            }
                        }
                    }
                }

                /* Значение в точке: поиск завершается и не выдаёт отсчёт из будущего. */
                for (TimeUs t = kT0 - 10 * kMs; t < historyEnd; t += 500) {
                    qint64 value = -1;
                    int index = -1;

                    const bool known = valueAtTime(reader, spans, t, value, &index);
                    const bool sound = known ? (index >= 0 && index < size && value == reader.valueAt(index)
                                                && reader.timeAt(index) <= t)
                                             : (value == -1 && index == -1);

                    if (!sound) {
                        QFAIL(qPrintable(QStringLiteral("at %1: sample %2, value %3").arg(ms(t)).arg(index).arg(value)));
                    }
                }

                qint64 value = 0;

                QVERIFY(!valueAtTime(reader, spans, kT0 - kSec, value));
                QVERIFY(!valueAtTime(reader, spans, historyEnd + kSec, value));
            }

            /* Вдали от стыка время устройства даёт обычные ответы. */
            const TraceReader dev(s.series, s.clock, TimeMode::Device);
            const QVector<AxisSpan> spans = axisSpans(s.clock, TimeMode::Device, s.clock.lastPc(), kHold);
            qint64 value = 0;

            QVERIFY(valueAtTime(dev, spans, kT0 + 50 * kMs, value));
            QCOMPARE(value, qint64(20 / stepMs));
            QVERIFY(valueAtTime(dev, spans, newFirst + 35 * kMs, value));
            QCOMPARE(value, qint64(1001 + 5 / stepMs));
        }
    }

    void tracesWorkOnTrimmedHistory()
    {
        Source s;

        /* Предел в 100 отсчётов при тысяче принятых: от истории остался только хвост. */
        s.series.setCapacity(100);
        fillChanging(s, 1000, 10);

        const int size = s.series.size();
        const int first = static_cast<int>(s.series.valueAt(0)); // значение равно номеру принятого отсчёта

        QVERIFY(size > 10 && size <= 100);
        QCOMPARE(first, 1000 - size);
        QCOMPARE(s.series.stored(), quint64(1000));

        const TimeUs firstTime = kT0 + first * 10 * kMs;
        const TimeUs lastTime = kT0 + 9990 * kMs;

        for (const TimeMode mode : kBothModes) {
            const TraceReader reader(s.series, s.clock, mode);
            const QVector<AxisSpan> spans = axisSpans(s.clock, mode, s.clock.lastPc(), kHold);
            const TimeUs from = kT0 - kSec;
            const TimeUs to = kT0 + 20 * kSec;

            /* Часы помнят приём с самого начала, а отсчёты - только оставшиеся. */
            QCOMPARE(spans.first().start, kT0);
            QCOMPARE(reader.size(), size);
            QCOMPARE(reader.timeAt(0), firstTime);
            QCOMPARE(reader.timeAt(size - 1), lastTime);
            QCOMPARE(reader.lowerBound(kT0), 0);
            QCOMPARE(reader.lowerBound(firstTime + 1), 1);

            /* Там, где отсчёты отброшены, значение неизвестно: луч начинается с первого оставшегося. */
            QVector<TraceRun> out = collect(s, mode, from, to, kMs);

            QCOMPARE(int(out.size()), size - 1);
            QVERIFY2(runsDefect(out, from, to).isEmpty(), qPrintable(runsDefect(out, from, to)));
            QVERIFY2(gapDefect(out).isEmpty(), qPrintable(gapDefect(out)));
            QCOMPARE(out.first().start, firstTime);
            QCOMPARE(out.first().first, qint64(first));
            QCOMPARE(out.first().samples, 1);
            QCOMPARE(out.last().end, lastTime);
            QCOMPARE(out.last().last, qint64(998));

            QCOMPARE(runs(s, mode, -1000, first * 10), QString());
            QCOMPARE(runs(s, mode, first * 10 - 50, first * 10 + 15),
                     QStringLiteral("%1..%2=%3; %2..%4=%5")
                         .arg(first * 10)
                         .arg(first * 10 + 10)
                         .arg(first)
                         .arg(first * 10 + 15)
                         .arg(first + 1));

            /* Плотные отрезки по оставшимся отсчётам. */
            out = collect(s, mode, from, to, 100 * kMs);

            QVERIFY2(runsDefect(out, from, to).isEmpty(), qPrintable(runsDefect(out, from, to)));
            QVERIFY2(lengthDefect(out, 100 * kMs).isEmpty(), qPrintable(lengthDefect(out, 100 * kMs)));
            QVERIFY2(gapDefect(out).isEmpty(), qPrintable(gapDefect(out)));
            QCOMPARE(int(out.size()), (size - 1 + 9) / 10);
            QCOMPARE(out.first().start, firstTime);
            QCOMPARE(out.first().min, qint64(first));
            QCOMPARE(out.last().end, lastTime);
            QCOMPARE(out.last().max, qint64(998));
            QCOMPARE(totalSamples(out), size - 1);

            qint64 value = -1;
            int index = -1;
            TimeUs edge = -1;

            QVERIFY(!valueAtTime(reader, spans, kT0 + 100 * kMs, value, &index));
            QVERIFY(!valueAtTime(reader, spans, firstTime - 1, value, &index));
            QCOMPARE(value, qint64(-1));
            QCOMPARE(index, -1);

            QVERIFY(valueAtTime(reader, spans, firstTime, value, &index));
            QCOMPARE(value, qint64(first));
            QCOMPARE(index, 0);

            QVERIFY(valueAtTime(reader, spans, firstTime + 25 * kMs, value, &index));
            QCOMPARE(value, qint64(first + 2));
            QCOMPARE(index, 2);

            QVERIFY(valueAtTime(reader, spans, lastTime, value, &index));
            QCOMPARE(value, qint64(999));
            QCOMPARE(index, size - 1);
            QVERIFY(!valueAtTime(reader, spans, lastTime + 1, value, &index));

            QVERIFY(!nearestEdge(reader, kT0, kSec, edge));
            QVERIFY(nearestEdge(reader, firstTime - 4 * kMs, 5 * kMs, edge));
            QCOMPARE(edge, firstTime);
        }
    }

    void zeroAndNegativeHoldNeverExtendSpan()
    {
        Source s;
        Source restarted;

        fillLagged(s);
        fillRestarted(restarted);

        const TimeUs holds[] = {0, -1, -kSec};
        const TimeUs sinceLast[] = {-100 * kMs, -1, 0, 1, 50 * kMs, 10 * kSec};

        /* Без времени удержания устройство живым не считается: интервал кончается на последнем пакете. */
        for (const TimeUs hold : holds) {
            for (const TimeUs since : sinceLast) {
                const TimeUs now = s.clock.lastPc() + since;

                QCOMPARE(describe(axisSpans(s.clock, TimeMode::Pc, now, hold)), QStringLiteral("0..320/0"));
                QCOMPARE(describe(axisSpans(s.clock, TimeMode::Device, now, hold)), QStringLiteral("0..300/0"));

                for (const TimeMode mode : kBothModes) {
                    QCOMPARE(describe(axisSpans(restarted.clock, mode, restarted.clock.lastPc() + since, hold)),
                             QStringLiteral("0..1000/0; 1900..2100/1"));
                }
            }
        }

        /* Вместе с интервалом кончается и последнее значение сигнала. */
        const TraceReader reader(s.series, s.clock, TimeMode::Pc);
        const TimeUs now = s.clock.lastPc() + 50 * kMs;
        qint64 value = 0;

        QVERIFY(valueAtTime(reader, axisSpans(s.clock, TimeMode::Pc, now, kHold), now, value));
        QVERIFY(!valueAtTime(reader, axisSpans(s.clock, TimeMode::Pc, now, 0), now, value));
        QVERIFY(!valueAtTime(reader, axisSpans(s.clock, TimeMode::Pc, now, -kSec), now, value));
    }
};

QTEST_APPLESS_MAIN(TestTrace)
#include "tst_trace.moc"
