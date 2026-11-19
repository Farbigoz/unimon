#include "unimon/core/deviceclock.h"

#include <algorithm>
#include <limits>

namespace um {

void DeviceClock::startEpoch(const TimeUs pc, const TimeUs dev)
{
    ClockSegment s;

    s.startPc = s.endPc = pc;
    s.startDev = s.endDev = dev;
    s.offset = pc - dev;
    s.epoch = m_nextEpoch++;
    m_segments.append(s);

    m_track = s.offset;
    m_suspect = false;
    m_generation++;
    resetDriftWindow(pc);
}

void DeviceClock::resetDriftWindow(const TimeUs pc)
{
    m_windowStart = pc;
    m_windowMin = std::numeric_limits<TimeUs>::max();
}

void DeviceClock::followDrift(const TimeUs pc, const TimeUs offset)
{
    const quint32 epoch = m_segments.last().epoch;

    /* Пакет дошёл быстрее всех прежних: сдвиг был завышен на задержку доставки. */
    if (offset < m_segments.last().offset) {
        setEpochOffset(epoch, offset);
    }

    m_windowMin = qMin(m_windowMin, offset);

    if (pc - m_windowStart < m_cfg.driftWindow) {
        return;
    }

    /*
     * Даже лучший пакет окна показал сдвиг больше принятого: часы устройства
     * отстают от часов ПК. Растём не быстрее, чем может уходить кварц; после
     * долгого молчания в счёт идёт не всё оно, а не больше двух окон.
     */
    const TimeUs shown = m_segments.last().offset;

    if (m_windowMin > shown) {
        const TimeUs elapsed = qMin(pc - m_windowStart, 2 * m_cfg.driftWindow);
        const TimeUs limit = elapsed * m_cfg.maxDriftPpm / 1000000;

        setEpochOffset(epoch, shown + qMin(m_windowMin - shown, limit));
    }

    resetDriftWindow(pc);
}

void DeviceClock::setEpochOffset(const quint32 epoch, const TimeUs offset)
{
    for (int i = m_segments.size() - 1; i >= 0 && m_segments[i].epoch == epoch; i--) {
        m_segments[i].offset = offset;
    }
}

DeviceClock::Stamp DeviceClock::feed(const TimeUs pc, const TimeUs devUs)
{
    if (m_segments.isEmpty()) {
        m_lastDev = m_curDev = devUs;
        m_lastPc = pc;
        startEpoch(pc, devUs);

        return {devUs, m_generation, false};
    }

    const TimeUs pcDelta = pc - m_lastPc;

    if (devUs - m_lastDev < -m_cfg.backwardTolerance) {
        /* Время ушло назад: устройство перезапустилось. */
        m_lastDev = m_curDev = devUs;
        m_lastPc = pc;
        startEpoch(pc, devUs);

        return {devUs, m_generation, true};
    }

    const TimeUs dev = devUs;
    const TimeUs offset = pc - dev;
    bool restarted = false;
    bool segmentStarted = false;

    if (m_suspect) {
        m_suspectMinOffset = qMin(m_suspectMinOffset, offset);

        if (qAbs(offset - m_track) <= m_cfg.mismatch) {
            /* Расхождение прошло: пакеты всего лишь задержались на ПК. Условный сегмент не нужен. */
            m_suspect = false;

            if (m_suspectSegment > 0 && m_suspectSegment == m_segments.size() - 1) {
                const ClockSegment cur = m_segments[m_suspectSegment];
                ClockSegment &prev = m_segments[m_suspectSegment - 1];

                if (prev.epoch == cur.epoch && cur.startPc - prev.endPc <= m_cfg.silence) {
                    prev.endPc = cur.endPc;
                    prev.endDev = qMax(prev.endDev, cur.endDev);
                    m_segments.removeLast();
                }
            }
        } else if (pc - m_suspectPc >= m_cfg.suspectHold) {
            /* Расхождение держится: это новая эпоха, и началась она с первого подозрительного пакета. */
            const quint32 epoch = m_nextEpoch++;

            for (int i = m_suspectSegment; i < m_segments.size(); i++) {
                m_segments[i].epoch = epoch;
                m_segments[i].offset = m_suspectMinOffset;
            }

            m_track = m_suspectMinOffset;
            m_suspect = false;
            restarted = true;
            resetDriftWindow(pc);
        }

        m_generation++;
    } else if (qAbs(offset - m_track) > m_cfg.mismatch) {
        m_suspect = true;
        m_suspectPc = pc;
        m_suspectMinOffset = offset;

        ClockSegment s = m_segments.last();

        s.startPc = s.endPc = pc;
        s.startDev = s.endDev = dev;
        m_segments.append(s);
        m_suspectSegment = m_segments.size() - 1;
        segmentStarted = true;
        m_generation++;
    } else {
        /*
         * Задержка приёма только увеличивает (tPc - tDev), поэтому вниз оценка
         * идёт сразу, а вверх медленно - ровно настолько, чтобы успевать за
         * уходом кварца.
         */
        if (offset < m_track) {
            m_track = offset;
        } else {
            m_track += (offset - m_track) / 64;
        }

        followDrift(pc, offset);
    }

    if (!segmentStarted && pcDelta > m_cfg.silence) {
        ClockSegment s = m_segments.last();

        s.startPc = s.endPc = pc;
        s.startDev = s.endDev = dev;
        m_segments.append(s);
        m_generation++;
    }

    ClockSegment &seg = m_segments.last();

    seg.endPc = pc;
    seg.endDev = qMax(seg.endDev, dev);

    if (dev >= m_lastDev) {
        m_lastDev = dev;
    }

    m_lastPc = pc;
    m_curDev = dev;

    return {dev, m_generation, restarted};
}

int DeviceClock::segmentAt(const TimeUs pc) const
{
    const auto it = std::upper_bound(m_segments.begin(), m_segments.end(), pc,
                                     [](const TimeUs t, const ClockSegment &s) { return t < s.startPc; });

    return static_cast<int>(it - m_segments.begin()) - 1;
}

TimeUs DeviceClock::toAxis(const TimeUs pc, const TimeUs dev) const
{
    const int index = segmentAt(pc);

    return (index < 0) ? pc : dev + m_segments[index].offset;
}

} // namespace um
