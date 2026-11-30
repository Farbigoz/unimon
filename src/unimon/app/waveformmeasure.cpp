/*
 * WaveformView: значения лучей - подпись значения и плашка под указателем, измерение
 * между курсорами, поиск смены и значения, переход к найденному и к меткам.
 */

#include "unimon/app/waveformview_p.h"

#include "unimon/core/timeformat.h"

#include <limits>

namespace um {

using namespace waveform;

namespace {

/* Русское "смена" при числе n: 1 смена, 2 смены, 5 смен, 21 смена. */
QString changesText(const int n)
{
    const int tens = n % 100;
    const int ones = n % 10;
    const char *word = "смен";

    if (tens < 11 || tens > 14) {
        if (ones == 1) {
            word = "смена";
        } else if (ones >= 2 && ones <= 4) {
            word = "смены";
        }
    }

    return QStringLiteral("%1 %2").arg(n).arg(QString::fromUtf8(word));
}

/* Разность чисел для измерения: всегда со знаком, чтобы было видно направление. */
QString signedNumber(const SignalInfo &signal, const double delta)
{
    /* Ноль без знака: и "-0", и "+0" сбивали бы с толку. */
    if (delta == 0.0) {
        return Registry::formatNumber(signal, 0.0);
    }

    const QString text = Registry::formatNumber(signal, delta);

    return delta > 0.0 ? QLatin1Char('+') + text : text;
}

/* У каких сигналов есть разность значений: у чисел. Бит, перечисление и строка - состояния. */
bool hasDifference(const SignalInfo &signal)
{
    return signal.kind == ValueKind::Unsigned || signal.kind == ValueKind::Signed || signal.kind == ValueKind::Float;
}

} // namespace

const QVector<AxisSpan> &WaveformView::spansFor(const int device, const TimeUs now)
{
    auto it = m_spanCache.find(device);

    if (it == m_spanCache.end()) {
        it = m_spanCache.insert(device, axisSpans(m_registry->device(device).clock, m_mode, now, kHoldUs));
    }

    return it.value();
}

TimeUs WaveformView::snapToEdge(const TimeUs t) const
{
    if (archiveActive()) {
        return archiveSnap(t);
    }

    const auto reach = static_cast<TimeUs>(static_cast<double>(m_axis.span()) * kSnapPx() / plotRect().width());
    TimeUs best = t;
    TimeUs bestDistance = std::numeric_limits<TimeUs>::max();

    /* Липнем только к тому, что видно: луч, прокрученный за край, курсор притягивать не должен. */
    for (int row = 0; row < m_layout.count(); row++) {
        const Trace &trace = m_layout.trace(row);

        if (trace.signal < 0 || !rowVisible(row)) {
            continue;
        }

        const SignalInfo &s = m_registry->signal(trace.signal);
        const TraceReader reader(s.series, m_registry->device(m_registry->group(s.group).device).clock, m_mode);
        TimeUs edge = 0;

        if (nearestEdge(reader, t, reach, edge) && qAbs(edge - t) < bestDistance) {
            bestDistance = qAbs(edge - t);
            best = edge;
        }
    }

    return best;
}

QString WaveformView::valueLabel(const SignalInfo &s, const QVector<AxisSpan> &spans, const TraceReader &reader) const
{
    /* Значение рядом с именем: под указателем мыши, иначе в X1, иначе на правом краю окна. */
    TimeUs at = m_hover ? m_hoverTime : (m_cursorSet[0] ? m_cursor[0] : m_axis.end());
    qint64 value = 0;

    /*
     * Правый край при слежении - это "сейчас", а приём живого устройства
     * кончается на задержку раньше: берём последнее, что от него известно.
     */
    if (!spans.isEmpty() && at > spans.last().end && at - spans.last().end <= kEdgeSlackUs) {
        at = spans.last().end;
    }

    return valueAtTime(reader, spans, at, value) ? shortValue(s, value) : QStringLiteral("—");
}

QString WaveformView::traceValueText(const int row)
{
    if (row < 0 || row >= m_layout.count()) {
        return QString();
    }

    const Trace &trace = m_layout.trace(row);

    if (trace.signal < 0) {
        return QStringLiteral("ожидается");
    }

    if (archiveActive()) {
        return archiveValueLabel(trace);
    }

    const SignalInfo &s = m_registry->signal(trace.signal);
    const int deviceId = m_registry->group(s.group).device;
    const TraceReader reader(s.series, m_registry->device(deviceId).clock, m_mode);

    return valueLabel(s, spansFor(deviceId, m_registry->now()), reader);
}

QString WaveformView::hoverValueText()
{
    if (!m_hover || m_dragging || m_selecting || m_dragCursor >= 0 || m_rowDrag >= 0 || m_hoverY < kRuler()) {
        return QString();
    }

    const int row = rowAt(m_hoverY);

    if (row < 0 || m_layout.trace(row).signal < 0) {
        return QString();
    }

    if (archiveActive()) {
        const QString text = archiveValueText(m_layout.trace(row), m_hoverTime, false);

        return text.isEmpty() ? QString()
                              : QStringLiteral("%1: %2").arg(m_layout.trace(row).path.section(QLatin1Char('/'), -1), text);
    }

    const SignalInfo &s = m_registry->signal(m_layout.trace(row).signal);
    const int deviceId = m_registry->group(s.group).device;
    const TraceReader reader(s.series, m_registry->device(deviceId).clock, m_mode);
    qint64 value = 0;

    if (!valueAtTime(reader, spansFor(deviceId, m_registry->now()), m_hoverTime, value)) {
        return QString();
    }

    return QStringLiteral("%1: %2").arg(m_layout.trace(row).path.section(QLatin1Char('/'), -1),
                                        Registry::formatValue(s, value));
}

bool WaveformView::measure(Trace &trace)
{
    if (!m_cursorSet[0] || !m_cursorSet[1] || trace.signal < 0) {
        return false;
    }

    if (archiveActive()) {
        return archiveMeasure(trace);
    }

    const SignalInfo &s = m_registry->signal(trace.signal);
    const int deviceId = m_registry->group(s.group).device;
    const QVector<AxisSpan> &spans = spansFor(deviceId, m_registry->now());
    const TimeUs spanEnd = spans.isEmpty() ? 0 : spans.last().end;

    /*
     * Ключ кэша - всё, от чего зависит ответ. При идущем приёме ревизия меняется
     * каждый кадр, но пересчёт - четыре деления пополам на луч, а не проход истории.
     */
    if (trace.measureValid && trace.measureFrom == m_cursor[0] && trace.measureTo == m_cursor[1]
        && trace.measureRevision == m_registry->revision() && trace.measureSpanEnd == spanEnd
        && trace.measureMode == m_mode && trace.measureSignal == trace.signal && !trace.measureText) {
        return true;
    }

    const TraceReader reader(s.series, m_registry->device(deviceId).clock, m_mode);
    const TimeUs from = qMin(m_cursor[0], m_cursor[1]);
    const TimeUs to = qMax(m_cursor[0], m_cursor[1]);

    trace.known1 = valueAtTime(reader, spans, m_cursor[0], trace.value1);
    trace.known2 = valueAtTime(reader, spans, m_cursor[1], trace.value2);

    /*
     * В истории только смены значения: смен в (from, to] столько, сколько там
     * отсчётов, - разность номеров первых отсчётов позже to и позже from. Самый
     * первый отсчёт сигнала - появление значения, а не смена, его не считаем.
     */
    const int afterFrom = qMax(1, reader.lowerBound(from + 1));
    const int afterTo = reader.lowerBound(to + 1);

    trace.changes = qMax(0, afterTo - afterFrom);
    trace.measureText = false;
    trace.approx = false;
    trace.measureFrom = m_cursor[0];
    trace.measureTo = m_cursor[1];
    trace.measureRevision = m_registry->revision();
    trace.measureSpanEnd = spanEnd;
    trace.measureMode = m_mode;
    trace.measureSignal = trace.signal;
    trace.measureValid = true;

    return true;
}

QString WaveformView::measureLine1(const Trace &trace) const
{
    const SignalInfo &s = m_registry->signal(trace.signal);
    const QString dash = QStringLiteral("—");

    /* У архива значения уже текстом: из участка или сводки (там это может быть размах). */
    if (trace.measureText) {
        return QStringLiteral("%1 → %2").arg(trace.text1.isEmpty() ? dash : trace.text1,
                                            trace.text2.isEmpty() ? dash : trace.text2);
    }

    return QStringLiteral("%1 → %2").arg(trace.known1 ? shortValue(s, trace.value1) : dash,
                                        trace.known2 ? shortValue(s, trace.value2) : dash);
}

QString WaveformView::measureLine2(const Trace &trace) const
{
    const SignalInfo &s = m_registry->signal(trace.signal);
    const QString changes = (trace.approx ? QStringLiteral("≈") : QString()) + changesText(trace.changes);

    if (!hasDifference(s) || !trace.known1 || !trace.known2) {
        return changes;
    }

    const double delta = Registry::toNumber(s, trace.value2) - Registry::toNumber(s, trace.value1);

    return QStringLiteral("Δ %1 · %2").arg(signedNumber(s, delta), changes);
}

QString WaveformView::traceMeasureText(const int row)
{
    if (row < 0 || row >= m_layout.count() || !measure(m_layout.trace(row))) {
        return QString();
    }

    return measureLine1(m_layout.trace(row)) + QStringLiteral(" · ") + measureLine2(m_layout.trace(row));
}

int WaveformView::traceChangeCount(const int row)
{
    if (row < 0 || row >= m_layout.count() || !measure(m_layout.trace(row))) {
        return -1;
    }

    return m_layout.trace(row).changes;
}

void WaveformView::reveal(const TimeUs t)
{
    if (t >= m_axis.start() && t <= m_axis.end()) {
        update();
        return;
    }

    /* Окно встаёт серединой на найденное: слева и справа видно, что было до и после. */
    setView(t - m_axis.span() / 2, m_axis.span());

    if (m_hover) {
        m_hoverTime = xToTime(m_hoverX);
    }

    updateStatus();
}

bool WaveformView::stepToChange(const bool forward, const int cursorIndex)
{
    const int index = (cursorIndex == 1) ? 1 : 0;

    if (m_layout.selected() < 0 || m_layout.selected() >= m_layout.count()) {
        setHint(QStringLiteral("Выберите луч щелчком по имени: стрелки ищут смены его значения"));
        return false;
    }

    const Trace &trace = m_layout.trace(m_layout.selected());

    if (trace.signal < 0) {
        setHint(QStringLiteral("Сигнала луча ещё нет"));
        return false;
    }

    const TimeUs from = m_cursorSet[index] ? m_cursor[index] : m_axis.middle();

    /* Архив: смена ищется по всему архиву - в участке, дальше по сводке и небольшим участкам. */
    if (archiveActive()) {
        TimeUs found = 0;

        if (!m_archive->findChange(trace.path, from, forward, m_mode, &found)) {
            setHint(forward ? QStringLiteral("Правее смен значения нет") : QStringLiteral("Левее смен значения нет"));
            return false;
        }

        m_hint.clear();
        placeCursorAt(index, found);
        reveal(found);

        return true;
    }

    const SignalInfo &s = m_registry->signal(trace.signal);
    const TraceReader reader(s.series, m_registry->device(m_registry->group(s.group).device).clock, m_mode);

    /* Смена - сохранённый отсчёт: строго правее - первый позже from, строго левее - последний раньше. */
    const int i = forward ? reader.lowerBound(from + 1) : reader.lowerBound(from) - 1;

    if (i < 0 || i >= reader.size()) {
        setHint(forward ? QStringLiteral("Правее смен значения нет") : QStringLiteral("Левее смен значения нет"));
        return false;
    }

    const TimeUs t = reader.timeAt(i);

    m_hint.clear();
    placeCursorAt(index, t);
    reveal(t);

    return true;
}

bool WaveformView::findValue(const int row, const ValueQuery &query, const bool forward)
{
    if (row < 0 || row >= m_layout.count() || m_layout.trace(row).signal < 0) {
        setHint(QStringLiteral("Сигнала луча ещё нет"));
        return false;
    }

    const Trace &trace = m_layout.trace(row);
    const SignalInfo &s = m_registry->signal(trace.signal);
    const TraceReader reader(s.series, m_registry->device(m_registry->group(s.group).device).clock, m_mode);

    /* Без X1 поиск идёт от начала окна, и отрезок, начатый ровно там, тоже годится. */
    const TimeUs from = m_cursorSet[0] ? m_cursor[0] : m_axis.start();
    const bool inclusive = !m_cursorSet[0] && forward;
    TimeUs found = 0;

    /* Архив: только в подробном участке; подсказку о том, что участка нет, ставит сам поиск. */
    if (archiveActive() && !archiveFindValue(trace, query, from, forward, inclusive, &found)) {
        if (m_hint.isEmpty()) {
            setHint(QStringLiteral("%1: в загруженном участке %2 такого значения нет")
                        .arg(m_layout.displayName(trace), forward ? QStringLiteral("правее") : QStringLiteral("левее")));
        }

        return false;
    }

    if (!archiveActive() && !findValueStart(reader, s, query, from, forward, inclusive, found)) {
        setHint(QStringLiteral("%1: %2 такого значения нет")
                    .arg(m_layout.displayName(trace), forward ? QStringLiteral("правее") : QStringLiteral("левее")));
        return false;
    }

    m_hint.clear();
    placeCursorAt(0, found);
    reveal(found);

    return true;
}

bool WaveformView::gotoMark(const bool forward)
{
    const QVector<Mark> &marks = m_marks->marks();
    const TimeUs centre = m_axis.middle();
    int target = -1;

    for (int i = 0; i < marks.size(); i++) {
        const TimeUs t = marks[i].start;

        if (!marks[i].visible) {
            continue;
        }

        if (forward && t > centre) {
            target = i;
            break;
        }

        if (!forward && t < centre) {
            target = i;
        }
    }

    if (target < 0) {
        setHint(marks.isEmpty() ? QStringLiteral("Меток нет: B ставит метку")
                                : (forward ? QStringLiteral("Правее меток нет") : QStringLiteral("Левее меток нет")));
        return false;
    }

    m_hint.clear();
    setView(marks[target].start - m_axis.span() / 2, m_axis.span());

    if (m_hover) {
        m_hoverTime = xToTime(m_hoverX);
    }

    updateStatus();

    return true;
}

void WaveformView::showRange(const TimeUs from, const TimeUs to)
{
    const TimeUs start = qMin(from, to);
    const TimeUs length = qMax(from, to) - start;

    setFollow(false);

    if (length * 10 > m_axis.span() * 8) {
        /* Отрезок не помещается в окно с запасом: окно растягивается под него, с полями по десятой части. */
        setView(start - length / 10, length + length / 5);
    } else if (start < m_axis.start() || start + length > m_axis.end()) {
        setView(start + length / 2 - m_axis.span() / 2, m_axis.span());
    }

    if (m_hover) {
        m_hoverTime = xToTime(m_hoverX);
    }

    updateStatus();
    update();
}

bool WaveformView::showMark(const int id)
{
    const Mark *mark = m_marks->find(id);

    if (!mark) {
        return false;
    }

    showRange(mark->start, mark->end);

    return true;
}

bool WaveformView::measureMark(const int id)
{
    const Mark *mark = m_marks->find(id);

    if (!mark) {
        return false;
    }

    m_cursor[0] = mark->start;
    m_cursorSet[0] = true;
    m_cursorSet[1] = mark->interval;

    if (mark->interval) {
        m_cursor[1] = mark->end;
    }

    m_nextCursor = 0;
    showRange(mark->start, mark->end);

    return true;
}

} // namespace um
