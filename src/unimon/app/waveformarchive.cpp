/*
 * WaveformView: большой архив по участкам (ArchiveView) - отрезки лучей по сводке и
 * подробному участку, значения и измерение, примагничивание и поиск, подкраска
 * участков по сводке и надпись в углу графика.
 */

#include "unimon/app/waveformview_p.h"

#include <QPainter>

#include <cmath>
#include <limits>

namespace um {

using namespace waveform;

namespace {

/* Разрешение сводки для надписи: "5 с", "1 мин", "21 мин", "2 ч", "1 ч 30 мин", "3 сут". */
QString resolutionText(const TimeUs us)
{
    const qint64 seconds = us / 1000000;

    if (seconds < 60) {
        return QStringLiteral("%1 с").arg(qMax<qint64>(1, seconds));
    }

    const qint64 minutes = seconds / 60;

    if (minutes < 60) {
        return QStringLiteral("%1 мин").arg(minutes);
    }

    const qint64 hours = minutes / 60;

    if (hours < 24) {
        return (minutes % 60) ? QStringLiteral("%1 ч %2 мин").arg(hours).arg(minutes % 60) : QStringLiteral("%1 ч").arg(hours);
    }

    return (hours % 24) ? QStringLiteral("%1 сут %2 ч").arg(hours / 24).arg(hours % 24) : QStringLiteral("%1 сут").arg(hours / 24);
}

} // namespace

void WaveformView::setArchive(ArchiveView *archive)
{
    if (archive == m_archive) {
        return;
    }

    if (m_archive) {
        disconnect(m_archive, nullptr, this, nullptr);
    }

    m_archive = archive;

    if (m_archive) {
        /* Новый участок - другие данные: измерения считаются заново, кадр рисуется. */
        connect(m_archive, &ArchiveView::windowChanged, this, [this] {
            for (int row = 0; row < m_layout.count(); row++) {
                m_layout.trace(row).measureValid = false;
            }

            updateStatus();
            update();
        });
        connect(m_archive, &ArchiveView::loadingChanged, this, [this] { update(); });
    }

    update();
}

ArchiveView *WaveformView::archive() const
{
    return m_archive;
}

bool WaveformView::archiveActive() const
{
    return m_archive && m_archive->isActive();
}

WaveformView::ArchiveFrame WaveformView::archiveFrame() const
{
    ArchiveFrame f;

    if (!archiveActive()) {
        return f;
    }

    const TimeUs start = m_axis.start();
    const TimeUs end = m_axis.end();
    const TimeUs duration = m_archive->reader()->durationUs();

    f.active = true;
    f.resolution = m_archive->summaryResolution(usPerPixel());
    f.loading = m_archive->isLoading();

    if (const ArchiveWindow *w = m_archive->window()) {
        f.detailFrom = qMax(start, w->fromUs());
        f.detailTo = qMin(end, w->toUs());
        f.detail = f.detailTo > f.detailFrom;
    }

    /* По сводке - то, что в окне есть от архива и не покрыто участком. */
    const TimeUs from = qMax<TimeUs>(start, 0);
    const TimeUs to = qMin(end, duration);

    f.summary = (to > from) && !(f.detail && f.detailFrom <= from && f.detailTo >= to);

    return f;
}

bool WaveformView::windowSignal(const QString &path, const Registry **registry, int *signal) const
{
    const ArchiveWindow *w = archiveActive() ? m_archive->window() : nullptr;

    if (!w) {
        return false;
    }

    *registry = &w->registry();
    *signal = w->registry().findSignal(path);

    return *signal >= 0;
}

void WaveformView::collectTraceRuns(const Trace &trace, const QVector<AxisSpan> &spans, QVector<TraceRun> &out)
{
    const TimeUs start = m_axis.start();
    const TimeUs end = m_axis.end();

    if (!archiveActive()) {
        const SignalInfo &s = m_registry->signal(trace.signal);
        const TraceReader reader(s.series, m_registry->device(m_registry->group(s.group).device).clock, m_mode);

        collectRuns(reader, spans, start, end, usPerPixel(), out);
        return;
    }

    /* Архив: в пределах участка - отсчёты, по краям - сводка; разрывы и эпохи - из очертания архива. */
    const ArchiveFrame f = archiveFrame();
    const TraceStyle style = m_layout.effectiveStyle(trace);
    const QVector<SignalSummary> &buckets = m_archive->summary(trace.path, start, end, f.resolution);

    out.clear();

    if (!f.detail) {
        summaryRuns(buckets, style, spans, start, end, out);
        return;
    }

    summaryRuns(buckets, style, spans, start, f.detailFrom, out);

    const Registry *registry = nullptr;
    int id = -1;

    if (windowSignal(trace.path, &registry, &id)) {
        const SignalInfo &s = registry->signal(id);
        const DeviceClock &clock = registry->device(registry->group(s.group).device).clock;
        const TraceReader reader(s.series, clock, m_mode);

        collectRuns(reader, axisSpans(clock, m_mode, m_registry->now(), kHoldUs), f.detailFrom, f.detailTo, usPerPixel(),
                    m_detailRuns);
        out += m_detailRuns;
    }

    summaryRuns(buckets, style, spans, f.detailTo, end, out);
}

QVector<TraceRun> WaveformView::traceRuns(const int row)
{
    QVector<TraceRun> out;

    if (row < 0 || row >= m_layout.count() || m_layout.trace(row).signal < 0) {
        return out;
    }

    const Trace &trace = m_layout.trace(row);
    const SignalInfo &s = m_registry->signal(trace.signal);
    const QVector<AxisSpan> spans =
        axisSpans(m_registry->device(m_registry->group(s.group).device).clock, m_mode, m_registry->now(), kHoldUs);

    collectTraceRuns(trace, spans, out);

    return out;
}

QString WaveformView::archiveValueText(const Trace &trace, const TimeUs t, const bool shortForm)
{
    if (trace.signal < 0) {
        return QString();
    }

    /* В участке - точно, как у захвата в памяти. */
    if (m_archive->covers(t, t)) {
        const Registry *registry = nullptr;
        int id = -1;
        qint64 value = 0;

        if (!windowSignal(trace.path, &registry, &id)) {
            return QString();
        }

        const SignalInfo &s = registry->signal(id);
        const DeviceClock &clock = registry->device(registry->group(s.group).device).clock;
        const TraceReader reader(s.series, clock, m_mode);

        if (!valueAtTime(reader, axisSpans(clock, m_mode, m_registry->now(), kHoldUs), t, value)) {
            return QString();
        }

        return shortForm ? shortValue(s, value) : Registry::formatValue(s, value);
    }

    SignalSummary bucket;
    SignalSummary prev;

    if (!m_archive->summaryAt(trace.path, t, archiveFrame().resolution, &bucket, &prev)) {
        return QString();
    }

    return summaryValueText(m_registry->signal(trace.signal), bucket, &prev, shortForm);
}

QString WaveformView::archiveValueLabel(const Trace &trace)
{
    const TimeUs at = m_hover ? m_hoverTime : (m_cursorSet[0] ? m_cursor[0] : qMin(m_axis.end(), m_registry->now()));
    const QString text = archiveValueText(trace, at, true);

    return text.isEmpty() ? QStringLiteral("—") : text;
}

bool WaveformView::archiveMeasure(Trace &trace)
{
    const TimeUs resolution = archiveFrame().resolution;

    if (trace.measureValid && trace.measureFrom == m_cursor[0] && trace.measureTo == m_cursor[1]
        && trace.measureWindow == m_archive->windowGeneration() && trace.measureResolution == resolution
        && trace.measureMode == m_mode && trace.measureSignal == trace.signal && trace.measureText) {
        return true;
    }

    const TimeUs from = qMin(m_cursor[0], m_cursor[1]);
    const TimeUs to = qMax(m_cursor[0], m_cursor[1]);
    const Registry *registry = nullptr;
    int id = -1;

    trace.measureText = true;
    trace.known1 = trace.known2 = false;
    trace.text1.clear();
    trace.text2.clear();
    trace.changes = 0;
    trace.approx = false;

    if (m_archive->covers(from, to)) {
        /* Оба курсора в участке: точно, как у захвата в памяти, только значения - текстом участка. */
        if (windowSignal(trace.path, &registry, &id)) {
            const SignalInfo &s = registry->signal(id);
            const DeviceClock &clock = registry->device(registry->group(s.group).device).clock;
            const TraceReader reader(s.series, clock, m_mode);
            const QVector<AxisSpan> spans = axisSpans(clock, m_mode, m_registry->now(), kHoldUs);

            trace.known1 = valueAtTime(reader, spans, m_cursor[0], trace.value1);
            trace.known2 = valueAtTime(reader, spans, m_cursor[1], trace.value2);
            trace.text1 = trace.known1 ? shortValue(s, trace.value1) : QString();
            trace.text2 = trace.known2 ? shortValue(s, trace.value2) : QString();
            trace.changes = qMax(0, reader.lowerBound(to + 1) - qMax(1, reader.lowerBound(from + 1)));
        }
    } else {
        /* По сводке: значение точное, если в интервале не было смен; смены - по минутам индекса. */
        const SignalInfo &s = m_registry->signal(trace.signal);
        const std::shared_ptr<const ArchiveReader> reader = m_archive->reader();
        const int signal = reader->findSignal(trace.path);

        for (int i = 0; i < 2; i++) {
            SignalSummary bucket;
            SignalSummary prev;

            if (m_archive->summaryAt(trace.path, m_cursor[i], resolution, &bucket, &prev)) {
                const QString text = summaryValueText(s, bucket, &prev, true);
                const bool exact = bucket.covered && bucket.known && bucket.changes == 0;

                (i == 0 ? trace.text1 : trace.text2) = text;
                (i == 0 ? trace.known1 : trace.known2) = exact;
                (i == 0 ? trace.value1 : trace.value2) = bucket.last;
            }
        }

        if (signal >= 0) {
            trace.changes = static_cast<int>(qMin<quint64>(reader->signalTotal(signal, from, to + 1).changes,
                                                           std::numeric_limits<int>::max()));
        }

        trace.approx = true;
    }

    trace.measureFrom = m_cursor[0];
    trace.measureTo = m_cursor[1];
    trace.measureWindow = m_archive->windowGeneration();
    trace.measureResolution = resolution;
    trace.measureMode = m_mode;
    trace.measureSignal = trace.signal;
    trace.measureValid = true;

    return true;
}

TimeUs WaveformView::archiveSnap(const TimeUs t) const
{
    const ArchiveWindow *w = m_archive->window();

    /* По сводке точных смен нет: курсор встаёт, где поставили. */
    if (!w || !m_archive->covers(t, t)) {
        return t;
    }

    const Registry &registry = w->registry();
    const auto reach = static_cast<TimeUs>(static_cast<double>(m_axis.span()) * kSnapPx() / plotRect().width());
    TimeUs best = t;
    TimeUs bestDistance = std::numeric_limits<TimeUs>::max();

    for (int row = 0; row < m_layout.count(); row++) {
        const Trace &trace = m_layout.trace(row);
        const int id = registry.findSignal(trace.path);

        if (trace.signal < 0 || id < 0 || !rowVisible(row)) {
            continue;
        }

        const SignalInfo &s = registry.signal(id);
        const TraceReader reader(s.series, registry.device(registry.group(s.group).device).clock, m_mode);
        TimeUs edge = 0;

        if (nearestEdge(reader, t, reach, edge) && qAbs(edge - t) < bestDistance) {
            bestDistance = qAbs(edge - t);
            best = edge;
        }
    }

    return best;
}

bool WaveformView::archiveFindValue(const Trace &trace, const ValueQuery &query, const TimeUs from, const bool forward,
                                    const bool inclusive, TimeUs *found)
{
    const ArchiveWindow *w = m_archive->window();
    const Registry *registry = nullptr;
    int id = -1;

    if (!w || !m_archive->covers(from, from)) {
        setHint(QStringLiteral("Поиск значения в архиве - в подробном участке: приблизьте окно к месту поиска"));
        return false;
    }

    if (!windowSignal(trace.path, &registry, &id)) {
        return false;
    }

    const SignalInfo &s = registry->signal(id);
    const TraceReader reader(s.series, registry->device(registry->group(s.group).device).clock, m_mode);

    /* За участком отсчёты неполны: найденное там не считается. */
    return findValueStart(reader, s, query, from, forward, inclusive, *found) && *found >= w->fromUs()
           && *found < w->toUs();
}

void WaveformView::drawArchiveTint(QPainter &p, const QRect &plot)
{
    const ArchiveFrame f = archiveFrame();

    if (!f.summary) {
        return;
    }

    /* Участок по сводке чуть подкрашен: видно, где луч приблизительный. */
    const TimeUs from = qMax<TimeUs>(m_axis.start(), 0);
    const TimeUs to = qMin(m_axis.end(), m_registry->now());
    QColor tint = colors().panel;

    tint.setAlpha(m_dark ? 150 : 170);

    const auto fill = [&](const TimeUs a, const TimeUs b) {
        if (b <= a) {
            return;
        }

        const double x0 = qBound<double>(plot.left(), timeToX(a), plot.right() + 1);
        const double x1 = qBound<double>(plot.left(), timeToX(b), plot.right() + 1);

        if (x1 > x0) {
            p.fillRect(QRectF(x0, plot.top(), x1 - x0, plot.height()), tint);
        }
    };

    if (f.detail) {
        fill(from, f.detailFrom);
        fill(f.detailTo, to);
    } else {
        fill(from, to);
    }
}

TimeUs WaveformView::archiveResolution() const
{
    return archiveFrame().resolution;
}

QString WaveformView::archiveBadgeText() const
{
    const ArchiveFrame f = archiveFrame();
    QStringList parts;

    if (f.summary) {
        parts.append(QStringLiteral("сводка по %1").arg(resolutionText(f.resolution)));
    }

    if (f.loading) {
        parts.append(QStringLiteral("загрузка участка…"));
    }

    return parts.join(QStringLiteral(" · "));
}

void WaveformView::drawArchiveBadge(QPainter &p, const QRect &plot)
{
    const QString text = archiveBadgeText();

    if (text.isEmpty()) {
        return;
    }

    /* В правом нижнем углу графика, мелко и приглушённо: подсказка, а не предупреждение. */
    const Colors &c = colors();
    const QFontMetrics fm(p.font());
    const QSize size(fm.horizontalAdvance(text) + 12, fm.height() + 4);
    const QRect plate(QPoint(plot.right() - size.width() - 4, plot.bottom() - size.height() - 3), size);
    QColor back = c.header;

    back.setAlpha(220);
    p.save();
    p.fillRect(plate, back);
    p.setPen(c.dim);
    p.drawText(plate, Qt::AlignCenter, text);
    p.restore();
}

} // namespace um
