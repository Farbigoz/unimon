#include "unimon/app/timeaxis.h"

#include <QDateTime>
#include <QFont>
#include <QFontMetrics>

#include <cmath>

namespace um {

namespace {

constexpr int kMinLabelPx = 110;
constexpr int kLabelGapPx = 24; // зазор между подписями: засечка, отступ текста и воздух

/*
 * Длительность для надписи масштаба: до трёх значащих цифр в самой крупной единице,
 * в которой выходит не меньше единицы, - "500 мкс", "20 мс", "1.5 мин", "12 ч".
 * У formatDuration минуты и часы пишутся как "1:30", а для масштаба нужны единицы.
 */
QString formatScaleDuration(const TimeUs us)
{
    struct Unit {
        TimeUs size;
        const char *name;
    };

    static const Unit units[] = {
        {TimeUs(3600) * 1000000, "ч"}, {TimeUs(60) * 1000000, "мин"}, {1000000, "с"}, {1000, "мс"}, {1, "мкс"},
    };

    for (const Unit &unit : units) {
        if (us < unit.size && unit.size > 1) {
            continue;
        }

        const double value = static_cast<double>(us) / static_cast<double>(unit.size);
        const int decimals = value >= 100.0 ? 0 : (value >= 10.0 ? 1 : 2);
        QString text = QString::number(value, 'f', decimals);

        /* Незначащие нули дроби не пишем: "2 с", а не "2.00 с". */
        if (text.contains(QLatin1Char('.'))) {
            while (text.endsWith(QLatin1Char('0'))) {
                text.chop(1);
            }

            if (text.endsWith(QLatin1Char('.'))) {
                text.chop(1);
            }
        }

        return text + QLatin1Char(' ') + QString::fromUtf8(unit.name);
    }

    return QString();
}

} // namespace

TimeUs LabelClock::offset() const
{
    if (!active()) {
        return 0;
    }

    /* Подписи - время суток: считаем от местной полуночи того дня, когда начат захват. */
    return static_cast<TimeUs>(QDateTime::fromMSecsSinceEpoch(originWallMs).time().msecsSinceStartOfDay()) * 1000;
}

QString LabelClock::date(const TimeUs t) const
{
    const qint64 ms = originWallMs + TimeAxis::floorTo(t, 1000) / 1000;

    return QDateTime::fromMSecsSinceEpoch(ms).date().toString(QStringLiteral("dd.MM"));
}

TimeUs TimeAxis::floorTo(const TimeUs t, const TimeUs step)
{
    const TimeUs q = t / step;

    return ((t % step) < 0 ? q - 1 : q) * step;
}

void TimeAxis::setSpan(const TimeUs span)
{
    m_span = qBound(kMinSpan, span, kMaxSpan);
}

void TimeAxis::zoomAround(const TimeUs anchor, const double factor)
{
    const TimeUs span = qBound(kMinSpan, static_cast<TimeUs>(std::llround(static_cast<double>(m_span) * factor)),
                               kMaxSpan);
    const double ratio = static_cast<double>(span) / static_cast<double>(m_span);

    m_start = anchor - static_cast<TimeUs>(std::llround(static_cast<double>(anchor - m_start) * ratio));
    m_span = span;
}

void TimeAxis::followTo(const TimeUs now, const int width, const bool quantize)
{
    TimeUs start = now - m_span;

    /*
     * Без квантования каждый край округлялся бы до пикселя сам по себе, и соседние
     * края то сходились, то расходились на пиксель. Остановленные часы - другое
     * дело: правый край стоит ровно на остановке.
     */
    if (quantize) {
        const double pixel = static_cast<double>(m_span) / width;

        if (pixel >= 1.0) {
            start = static_cast<TimeUs>(std::llround(std::floor(static_cast<double>(start) / pixel) * pixel));
        }
    }

    /* Левее нуля данных нет: в начале захвата окно стоит и заполняется слева направо. */
    m_start = qMax<TimeUs>(0, start);
}

double TimeAxis::timeToX(const TimeUs t, const QRect &plot) const
{
    const double x = plot.left() + static_cast<double>(t - m_start) * plot.width() / static_cast<double>(m_span);

    /* Далеко за краями координаты всё равно не видны, а рисованию огромные числа вредят. */
    return qBound(plot.left() - 16.0, x, plot.right() + 16.0);
}

TimeUs TimeAxis::xToTime(const int x, const QRect &plot) const
{
    return m_start + pixelsToTime(x - plot.left(), plot.width());
}

TimeUs TimeAxis::pixelsToTime(const int pixels, const int width) const
{
    return static_cast<TimeUs>(std::llround(static_cast<double>(pixels) * static_cast<double>(m_span) / width));
}

TimeUs TimeAxis::usPerPixel(const int width) const
{
    return qMax<TimeUs>(1, m_span / width);
}

RulerScale TimeAxis::rulerScale(const int width, const LabelClock &clock, const QFont &font) const
{
    RulerScale scale;

    scale.offset = clock.offset();
    scale.ticks = chooseTicks(m_span, width, kMinLabelPx);

    if (clock.active()) {
        /*
         * Подпись реального времени длиннее: расстояние между делениями берётся по
         * самой длинной подписи, какая бывает при шаге не крупнее найденного.
         */
        QString sample = QStringLiteral("00:00:00");
        const int digits = axisDecimals(scale.ticks.majorStep);

        if (digits > 0) {
            sample += QLatin1Char('.') + QString(digits, QLatin1Char('0'));
        }

        const int minLabel = qMax(kMinLabelPx, QFontMetrics(font).horizontalAdvance(sample) + kLabelGapPx);

        scale.ticks = chooseTicks(m_span, width, minLabel);
    }

    scale.valid = scale.ticks.minorStep > 0 && scale.ticks.majorStep > 0 && m_span / scale.ticks.minorStep <= 4000;

    return scale;
}

QVector<TimeUs> TimeAxis::majorTicks(const RulerScale &scale) const
{
    QVector<TimeUs> result;

    if (!scale.valid) {
        return result;
    }

    const TimeUs last = end();

    for (TimeUs u = floorTo(m_start + scale.offset, scale.ticks.majorStep); u - scale.offset <= last;
         u += scale.ticks.majorStep) {
        if (u - scale.offset >= m_start) {
            result.append(u - scale.offset);
        }
    }

    return result;
}

QStringList TimeAxis::majorTickLabels(const RulerScale &scale, const LabelClock &clock) const
{
    QStringList labels;

    for (const TimeUs t : majorTicks(scale)) {
        labels.append(tickLabel(t + scale.offset, scale.ticks.majorStep, clock));
    }

    return labels;
}

/* На полночь приходится деление, кратное суткам. */
QString TimeAxis::tickLabel(const TimeUs u, const TimeUs majorStep, const LabelClock &clock)
{
    if (!clock.active()) {
        return formatAxisTime(u, majorStep);
    }

    if (floorTo(u, kDayUs) == u) {
        return clock.date(u - clock.offset());
    }

    return formatClockTime(u, majorStep);
}

QString TimeAxis::scaleText(const RulerScale &scale) const
{
    const QString window = QStringLiteral("окно %1").arg(formatScaleDuration(m_span));

    /* Деления не рисуются (график в несколько пикселей): цену деления назвать нельзя. */
    if (!scale.valid) {
        return window;
    }

    return QStringLiteral("%1/дел · %2").arg(formatScaleDuration(scale.ticks.majorStep), window);
}

bool TimeAxis::crossesMidnight(const LabelClock &clock, const TimeUs now) const
{
    const TimeUs offset = clock.offset();

    /* Захват начался в пределах суток (offset < сутки): перешёл полночь, когда offset + now дошёл до суток. */
    return offset + now >= kDayUs || floorTo(m_start + offset, kDayUs) != floorTo(end() + offset, kDayUs);
}

QString TimeAxis::statusTime(const TimeUs t, const TimeUs step, const LabelClock &clock, const TimeUs now) const
{
    if (!clock.active()) {
        return formatAxisTime(t, step);
    }

    const QString time = formatClockTime(t + clock.offset(), step);

    return crossesMidnight(clock, now) ? clock.date(t) + QLatin1Char(' ') + time : time;
}

} // namespace um
