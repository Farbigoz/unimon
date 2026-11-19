#include "unimon/core/trace.h"

#include <algorithm>

namespace um {

namespace {

/*
 * Конец приёма эпохи: конец последнего интервала с этой эпохой. Эпохи в spans
 * идут по неубыванию (так сегменты выдаёт DeviceClock), поэтому поиск двоичный.
 * false, если интервала с такой эпохой нет.
 */
bool epochEnd(const QVector<AxisSpan> &spans, const quint32 epoch, TimeUs &end)
{
    const auto it = std::upper_bound(spans.begin(), spans.end(), epoch,
                                     [](const quint32 e, const AxisSpan &s) { return e < s.epoch; });

    if (it == spans.begin() || (it - 1)->epoch != epoch) {
        return false;
    }

    end = (it - 1)->end;

    return true;
}

/* Обрезает отрезок окном и выдаёт его, если от него что-то осталось. */
void emitRun(TraceRun run, const TimeUs from, const TimeUs to, QVector<TraceRun> &out)
{
    run.start = qMax(run.start, from);
    run.end = qMin(run.end, to);

    if (run.start < run.end) {
        out.append(run);
    }
}

} // namespace

QVector<AxisSpan> axisSpans(const DeviceClock &clock, const TimeMode mode, const TimeUs nowPc, const TimeUs holdUs)
{
    const QVector<ClockSegment> &segments = clock.segments();
    QVector<AxisSpan> spans;

    if (segments.isEmpty()) {
        return spans;
    }

    spans.reserve(segments.size());

    for (const ClockSegment &s : segments) {
        AxisSpan span;

        if (mode == TimeMode::Pc) {
            span.start = s.startPc;
            span.end = s.endPc;
        } else {
            span.start = s.startDev + s.offset;
            span.end = s.endDev + s.offset;
        }

        span.epoch = s.epoch;
        spans.append(span);
    }

    /* Живое устройство: последний интервал тянется до "сейчас". */
    const TimeUs sinceLast = nowPc - clock.lastPc();

    if (sinceLast >= 0 && sinceLast <= holdUs) {
        spans.last().end += sinceLast;
    }

    return spans;
}

TraceReader::TraceReader(const SignalSeries &series, const DeviceClock &clock, const TimeMode mode)
    : m_series(series), m_clock(clock), m_mode(mode)
{
}

int TraceReader::size() const
{
    return m_series.size();
}

TimeUs TraceReader::timeAt(const int i) const
{
    const TimeUs pc = m_series.pcAt(i);

    if (m_mode == TimeMode::Pc) {
        return pc;
    }

    const int index = segmentFor(pc);

    return (index < 0) ? pc : m_series.devAt(i) + m_clock.segments()[index].offset;
}

qint64 TraceReader::valueAt(const int i) const
{
    return m_series.valueAt(i);
}

quint32 TraceReader::epochAt(const int i) const
{
    const int index = segmentFor(m_series.pcAt(i));

    return (index < 0) ? 0 : m_clock.segments()[index].epoch;
}

int TraceReader::segmentFor(const TimeUs pc) const
{
    const QVector<ClockSegment> &segments = m_clock.segments();
    const int hint = m_segmentHint;

    if (hint >= 0 && hint < segments.size() && segments[hint].startPc <= pc
        && (hint + 1 == segments.size() || pc < segments[hint + 1].startPc)) {
        return hint;
    }

    m_segmentHint = m_clock.segmentAt(pc);

    return m_segmentHint;
}

int TraceReader::lowerBound(const TimeUs t) const
{
    int lo = 0;
    int hi = size();

    while (lo < hi) {
        const int mid = lo + (hi - lo) / 2;

        if (timeAt(mid) < t) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }

    return lo;
}

void collectRuns(const TraceReader &reader, const QVector<AxisSpan> &spans, const TimeUs from, const TimeUs to,
                 const TimeUs minRun, QVector<TraceRun> &out)
{
    out.clear();

    const int size = reader.size();

    if (size == 0 || from >= to) {
        return;
    }

    /* Отсчёт, действующий на момент from: последний перед первым с временем >= from. */
    int i = reader.lowerBound(from);

    if (i > 0) {
        i--;
    }

    const TimeUs pixel = qMax<TimeUs>(1, minRun);
    TraceRun dense; // копится из коротких отрезков; samples == 0 - пусто
    quint32 denseEpoch = 0;

    TimeUs start = reader.timeAt(i);
    quint32 epoch = reader.epochAt(i);

    while (start < to) {
        const bool hasNext = (i + 1 < size);
        const TimeUs nextStart = hasNext ? reader.timeAt(i + 1) : 0;
        const quint32 nextEpoch = hasNext ? reader.epochAt(i + 1) : 0;
        TimeUs end = start;

        if (hasNext && nextEpoch == epoch) {
            end = nextStart;
        } else {
            /* Последний отсчёт эпохи; без интервала приёма end остаётся равным start. */
            epochEnd(spans, epoch, end);
        }

        /* В счёт идут только отрезки, задевающие окно: за его краями плотный отрезок не растёт. */
        if (end > start && end > from) {
            const qint64 value = reader.valueAt(i);
            const bool isShort = (end - start < pixel);

            if (isShort && dense.samples > 0 && denseEpoch == epoch && dense.end == start) {
                dense.end = end;
                dense.min = qMin(dense.min, value);
                dense.max = qMax(dense.max, value);
                dense.last = value;
                dense.samples++;
            } else {
                if (dense.samples > 0) {
                    emitRun(dense, from, to, out);
                    dense.samples = 0;
                }

                TraceRun run;

                run.start = start;
                run.end = end;
                run.min = run.max = run.first = run.last = value;
                run.samples = 1;

                if (isShort) {
                    dense = run;
                    denseEpoch = epoch;
                } else {
                    emitRun(run, from, to, out);
                }
            }

            if (dense.samples > 0 && dense.end - dense.start >= pixel) {
                /* Плотный отрезок дорос до пикселя: дальше начнётся следующий. */
                emitRun(dense, from, to, out);
                dense.samples = 0;
            } else if (dense.samples >= kDenseScan && hasNext) {
                /*
                 * В пикселе слишком много отсчётов: остальные не читаем, а
                 * переходим сразу к последнему перед границей пикселя. Он
                 * обработается обычным путём и закроет плотный отрезок.
                 */
                /* За правый край окна не уходим: отсчёты вне окна в отрезки не входят. */
                const int last = reader.lowerBound(qMin(dense.start + pixel, to)) - 1;

                if (last > i + 1 && reader.epochAt(last) == epoch && reader.timeAt(last) >= dense.end) {
                    /* Отрезок теперь кончается на отсчёте last, значит последнее значение в нём - предыдущего. */
                    dense.samples += last - (i + 1);
                    dense.end = reader.timeAt(last);
                    dense.last = reader.valueAt(last - 1);
                    dense.min = qMin(dense.min, dense.last);
                    dense.max = qMax(dense.max, dense.last);

                    i = last;
                    start = dense.end;
                    continue;
                }
            }
        }

        if (!hasNext) {
            break;
        }

        i++;
        start = nextStart;
        epoch = nextEpoch;
    }

    if (dense.samples > 0) {
        emitRun(dense, from, to, out);
    }
}

bool valueAtTime(const TraceReader &reader, const QVector<AxisSpan> &spans, const TimeUs t, qint64 &value,
                 int *sampleIndex)
{
    /* Последний отсчёт с временем <= t стоит перед первым с временем > t. */
    const int size = reader.size();
    int lo = 0;
    int hi = size;

    while (lo < hi) {
        const int mid = lo + (hi - lo) / 2;

        if (reader.timeAt(mid) <= t) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }

    const int i = lo - 1;

    if (i < 0) {
        return false;
    }

    const quint32 epoch = reader.epochAt(i);

    /* До следующего отсчёта той же эпохи значение известно, иначе - только до конца приёма эпохи. */
    if (i + 1 >= size || reader.epochAt(i + 1) != epoch) {
        TimeUs end = 0;

        if (!epochEnd(spans, epoch, end) || t > end) {
            return false;
        }
    }

    value = reader.valueAt(i);

    if (sampleIndex) {
        *sampleIndex = i;
    }

    return true;
}

bool nearestEdge(const TraceReader &reader, const TimeUs t, const TimeUs maxDistance, TimeUs &edge)
{
    const int size = reader.size();

    if (size == 0) {
        return false;
    }

    /* Ближайший - один из двух соседей t: первый не раньше него или последний до него. */
    const int after = reader.lowerBound(t);
    TimeUs best = 0;

    if (after == 0) {
        best = reader.timeAt(0);
    } else {
        best = reader.timeAt(after - 1);

        if (after < size) {
            const TimeUs next = reader.timeAt(after);

            if (next - t < t - best) {
                best = next;
            }
        }
    }

    if (qAbs(best - t) > maxDistance) {
        return false;
    }

    edge = best;

    return true;
}

} // namespace um
