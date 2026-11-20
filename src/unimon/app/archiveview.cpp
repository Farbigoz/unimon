#include "unimon/app/archiveview.h"

#include <algorithm>
#include <cmath>

namespace um {

namespace {

/* Сводка кэшируется кусками по стольку интервалов: сдвиг окна на кадр её не пересчитывает. */
constexpr qint64 kCacheChunkBuckets = 256;

qint64 floorDiv(const qint64 a, const qint64 b)
{
    return (a >= 0) ? a / b : -((-a + b - 1) / b);
}

qint64 ceilDiv(const qint64 a, const qint64 b)
{
    return -floorDiv(-a, b);
}

bool numeric(const SignalInfo &signal)
{
    return signal.kind == ValueKind::Unsigned || signal.kind == ValueKind::Signed || signal.kind == ValueKind::Float;
}

/* Эпохи приёма: от начала первого интервала эпохи до конца последнего. */
QVector<AxisSpan> epochRanges(const QVector<AxisSpan> &spans)
{
    QVector<AxisSpan> out;

    for (const AxisSpan &s : spans) {
        if (!out.isEmpty() && out.last().epoch == s.epoch) {
            out.last().end = qMax(out.last().end, s.end);
        } else {
            out.append(s);
        }
    }

    return out;
}

/* Отрезок в список; вплотную к последнему с тем же постоянным значением - сливается с ним. */
void appendRun(QVector<TraceRun> &out, const TraceRun &run)
{
    if (!out.isEmpty()) {
        TraceRun &last = out.last();

        if (last.end == run.start && last.samples == 1 && run.samples == 1 && last.first == run.first) {
            last.end = run.end;
            return;
        }
    }

    out.append(run);
}

} // namespace

void summaryRuns(const QVector<SignalSummary> &buckets, const TraceStyle style, const QVector<AxisSpan> &spans,
                 const TimeUs from, const TimeUs to, QVector<TraceRun> &out)
{
    const QVector<AxisSpan> ranges = epochRanges(spans);
    const SignalSummary *prev = nullptr;

    for (const SignalSummary &b : buckets) {
        const SignalSummary *carry = prev;

        prev = &b;

        if (b.endUs <= from || b.startUs >= to || !b.covered) {
            continue;
        }

        const bool carriedKnown = carry && carry->known && carry->endUs == b.startUs;
        const qint64 carried = carriedKnown ? carry->last : 0;
        TraceRun run;

        if (b.changes == 0) {
            if (!b.known) {
                continue;
            }

            run.samples = 1;
            run.first = run.last = run.min = run.max = b.last;
        } else if (style == TraceStyle::Analog || style == TraceStyle::Bit) {
            if (!b.known && !b.hasRange) {
                continue;
            }

            qint64 lo = b.hasRange ? b.min : b.last;
            qint64 hi = b.hasRange ? b.max : b.last;

            if (carriedKnown) {
                lo = qMin(lo, carried);
                hi = qMax(hi, carried);
            }

            if (b.known) {
                lo = qMin(lo, b.last);
                hi = qMax(hi, b.last);
            }

            run.samples = static_cast<int>(qMin<quint32>(b.changes, 1000000)) + 1;
            run.min = lo;
            run.max = hi;
            run.first = carriedKnown ? carried : lo;
            run.last = b.known ? b.last : run.first;

            /* Бит с одной сменой на новое значение - чистый фронт в начале интервала, а не плотный отрезок. */
            if (style == TraceStyle::Bit && b.known && b.changes == 1 && (!carriedKnown || carried != b.last)) {
                run.samples = 1;
                run.first = run.last = run.min = run.max = b.last;
            }
        } else {
            if (!b.known) {
                continue;
            }

            run.samples = 1;
            run.first = run.last = run.min = run.max = b.last;
        }

        const TimeUs start = qMax(b.startUs, from);
        const TimeUs end = qMin(b.endUs, to);

        if (end <= start) {
            continue;
        }

        if (ranges.isEmpty()) {
            run.start = start;
            run.end = end;
            appendRun(out, run);
            continue;
        }

        for (const AxisSpan &r : ranges) {
            if (r.end <= start) {
                continue;
            }

            if (r.start >= end) {
                break;
            }

            run.start = qMax(start, r.start);
            run.end = qMin(end, r.end);

            if (run.end > run.start) {
                appendRun(out, run);
            }
        }
    }
}

QString summaryValueText(const SignalInfo &signal, const SignalSummary &bucket, const SignalSummary *prev,
                         const bool shortForm)
{
    if (!bucket.covered) {
        return QString();
    }

    const auto text = [&signal, shortForm](const qint64 value, const QString &string) {
        if (signal.kind == ValueKind::Text) {
            return string;
        }

        if (shortForm && signal.kind == ValueKind::Enum && signal.dict) {
            const QString name = signal.dict->nameOf(value);

            if (!name.isEmpty()) {
                return name;
            }
        }

        return Registry::formatValue(signal, value);
    };

    if (bucket.changes == 0) {
        return bucket.known ? text(bucket.last, bucket.lastText) : QString();
    }

    const bool prevKnown = prev && prev->known && prev->endUs == bucket.startUs;

    /* У чисел - размах за интервал: наименьшее и наибольшее показываемое число. */
    if (numeric(signal) && bucket.hasRange) {
        QVector<qint64> keys{bucket.min, bucket.max};

        if (prevKnown) {
            keys.append(prev->last);
        }

        if (bucket.known) {
            keys.append(bucket.last);
        }

        qint64 lo = keys.first();
        qint64 hi = keys.first();

        for (const qint64 k : keys) {
            if (Registry::toNumber(signal, k) < Registry::toNumber(signal, lo)) {
                lo = k;
            }

            if (Registry::toNumber(signal, k) > Registry::toNumber(signal, hi)) {
                hi = k;
            }
        }

        return (lo == hi) ? text(lo, QString()) : QStringLiteral("%1 … %2").arg(text(lo, QString()), text(hi, QString()));
    }

    return QStringLiteral("%1 → %2").arg(prevKnown ? text(prev->last, prev->lastText) : QStringLiteral("?"),
                                         bucket.known ? text(bucket.last, bucket.lastText) : QStringLiteral("—"));
}

ArchiveView::ArchiveView(QObject *parent) : QObject(parent)
{
}

ArchiveView::~ArchiveView()
{
    /* Загрузчик дожидается своих потоков; участок - после него, в этом потоке. */
    delete m_loader;
    m_loader = nullptr;
}

void ArchiveView::setReader(std::shared_ptr<const ArchiveReader> reader)
{
    if (reader == m_reader) {
        return;
    }

    delete m_loader;
    m_loader = nullptr;

    m_window.reset();
    m_cache.clear();
    m_reader = std::move(reader);
    m_request = 0;
    m_loads = 0;
    m_failedFrom = m_failedTo = 0;
    m_generation++;

    if (m_reader) {
        m_loader = new ArchiveWindowLoader(m_reader, this);
        connect(m_loader, &ArchiveWindowLoader::finished, this, &ArchiveView::onFinished);
    }

    setLoading(false);
    emit windowChanged();
}

TimeUs ArchiveView::summaryResolution(const TimeUs usPerPixel) const
{
    const TimeUs pixel = qMax<TimeUs>(1, usPerPixel);

    if (!m_reader) {
        return pixel;
    }

    const TimeUs bucket = qMax<TimeUs>(1, m_reader->bucketUs());
    const TimeUs coarse = qMax(bucket, m_reader->overviewBucketUs());
    const TimeUs base = (pixel >= coarse) ? coarse : bucket;

    return ceilDiv(pixel, base) * base;
}

const QVector<SignalSummary> &ArchiveView::summary(const QString &path, const TimeUs from, const TimeUs to,
                                                   const TimeUs resolution)
{
    const int signal = m_reader ? m_reader->findSignal(path) : -1;

    if (signal < 0 || resolution <= 0) {
        return m_none;
    }

    /* Запрос - в пределах архива с запасом куска: за краями интервалы пусты, а считать их незачем. */
    const TimeUs chunk = resolution * kCacheChunkBuckets;
    const TimeUs lo = -chunk;
    const TimeUs hi = ceilDiv(m_reader->durationUs() + 1, resolution) * resolution + chunk;
    const TimeUs needFrom = qBound(lo, from - resolution, hi);
    const TimeUs needTo = qBound(lo, to, hi);
    Cached &c = m_cache[path];

    if (c.resolution == resolution && c.from <= needFrom && needTo <= c.to) {
        return c.buckets;
    }

    c.resolution = resolution;
    c.from = qMax(lo, floorDiv(needFrom, chunk) * chunk);
    c.to = qMin(hi, qMax(c.from + resolution, ceilDiv(needTo, chunk) * chunk));
    c.buckets = m_reader->signalSummary(signal, c.from, c.to, resolution);

    return c.buckets;
}

bool ArchiveView::summaryAt(const QString &path, const TimeUs t, const TimeUs resolution, SignalSummary *bucket,
                            SignalSummary *prev)
{
    const QVector<SignalSummary> &buckets = summary(path, t, t + 1, resolution);

    for (int k = 0; k < buckets.size(); k++) {
        if (buckets[k].startUs <= t && t < buckets[k].endUs) {
            *bucket = buckets[k];
            *prev = (k > 0) ? buckets[k - 1] : SignalSummary();

            return true;
        }
    }

    return false;
}

bool ArchiveView::covers(TimeUs from, TimeUs to) const
{
    if (!m_window || !m_reader) {
        return false;
    }

    const TimeUs end = m_reader->durationUs();

    from = qBound<TimeUs>(0, from, end);
    to = qBound<TimeUs>(0, to, end);

    return m_window->fromUs() <= from && to <= m_window->toUs();
}

bool ArchiveView::pending(TimeUs *from, TimeUs *to) const
{
    if (!m_loading) {
        return false;
    }

    if (from) {
        *from = m_pendingFrom;
    }

    if (to) {
        *to = m_pendingTo;
    }

    return true;
}

void ArchiveView::setWindowLimits(const TimeUs minUs, const TimeUs maxUs)
{
    m_minWindow = qMax<TimeUs>(1, minUs);
    m_maxWindow = qMax(m_minWindow, maxUs);
}

void ArchiveView::request(const TimeUs from, const TimeUs to)
{
    if (!m_reader || !m_loader) {
        return;
    }

    /* Окно широкое: подробности не нужны, начатая загрузка - лишняя работа. */
    if (to - from > m_detailSpan) {
        if (m_loading) {
            m_loader->cancel();
            m_request = 0;
            setLoading(false);
        }

        return;
    }

    const TimeUs end = m_reader->durationUs();
    const TimeUs a = qBound<TimeUs>(0, from, end);
    const TimeUs b = qBound<TimeUs>(0, to, end);

    if (covers(a, b) || (m_loading && m_pendingFrom <= a && b <= m_pendingTo)) {
        return;
    }

    /* Участок втрое шире окна, серединой на нём: сдвиг на окно в любую сторону его не перезагружает. */
    const TimeUs length = qMax(b - a + 1, qBound(m_minWindow, 3 * (b - a), m_maxWindow));
    TimeUs wf = a + (b - a) / 2 - length / 2;
    TimeUs wt = wf + length;

    if (wf < 0) {
        wt -= wf;
        wf = 0;
    }

    if (wt > end + 1) {
        wf = qMax<TimeUs>(0, wf - (wt - end - 1));
        wt = end + 1;
    }

    /* Этот участок только что не загрузился: не повторяем на каждом кадре. */
    if (wf == m_failedFrom && wt == m_failedTo) {
        return;
    }

    m_pendingFrom = wf;
    m_pendingTo = wt;
    m_request = m_loader->load(wf, wt);
    m_loads++;
    setLoading(true);
}

void ArchiveView::onFinished(const quint64 request, const bool ok, const QString &)
{
    if (request != m_request || !m_loader) {
        return;
    }

    m_request = 0;

    std::unique_ptr<ArchiveWindow> window = ok ? m_loader->takeWindow() : nullptr;

    if (window) {
        m_window = std::move(window);
        m_generation++;
        m_failedFrom = m_failedTo = 0;
    } else {
        m_failedFrom = m_pendingFrom;
        m_failedTo = m_pendingTo;
    }

    setLoading(false);

    if (ok) {
        emit windowChanged();
    }
}

void ArchiveView::setLoading(const bool on)
{
    if (m_loading == on) {
        return;
    }

    m_loading = on;
    emit loadingChanged(on);
}

bool ArchiveView::findChange(const QString &path, const TimeUs t, const bool forward, const TimeMode mode,
                             TimeUs *found) const
{
    const int signal = m_reader ? m_reader->findSignal(path) : -1;

    if (signal < 0) {
        return false;
    }

    /* Ближайший отсчёт правее или левее t в реестре участка; limit - правее только до него (дальше участок неполон). */
    const auto search = [&](const Registry &registry, const TimeUs limit, TimeUs *at) {
        const int id = registry.findSignal(path);

        if (id < 0) {
            return false;
        }

        const SignalInfo &s = registry.signal(id);
        const TraceReader reader(s.series, registry.device(registry.group(s.group).device).clock, mode);
        const int i = forward ? reader.lowerBound(t + 1) : reader.lowerBound(t) - 1;

        if (i < 0 || i >= reader.size() || (forward && reader.timeAt(i) >= limit)) {
            return false;
        }

        *at = reader.timeAt(i);

        return true;
    };

    /*
     * Левее: в участке, начатом в t, значение на его начало - отсчёт последней
     * смены со своим временем, где бы она ни была.
     */
    if (!forward) {
        if (m_window && m_window->fromUs() <= t - 1 && t <= m_window->toUs()) {
            return search(m_window->registry(), t, found);
        }

        const std::unique_ptr<ArchiveWindow> w = m_reader->loadWindow(t - 1, t);

        return w && search(w->registry(), t, found);
    }

    if (m_window && m_window->fromUs() <= t && t < m_window->toUs() && search(m_window->registry(), m_window->toUs(), found)) {
        return true;
    }

    /* Правее: интервалы сводки со сменами по порядку, в каждом - небольшой участок. */
    const TimeUs bucket = m_reader->bucketUs();

    for (const SignalSummary &s :
         m_reader->signalSummary(signal, t - bucket, m_reader->durationUs() + 1, m_reader->overviewBucketUs())) {
        if (s.changes == 0 || s.endUs + bucket <= t) {
            continue;
        }

        const TimeUs from = qMax(t, s.startUs - bucket);
        const std::unique_ptr<ArchiveWindow> w = m_reader->loadWindow(from, s.endUs + bucket);

        if (w && search(w->registry(), w->toUs(), found)) {
            return true;
        }
    }

    return false;
}

} // namespace um
