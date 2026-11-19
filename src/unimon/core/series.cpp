#include "unimon/core/series.h"

#include <algorithm>

namespace um {

void SignalSeries::append(const TimeUs pc, TimeUs dev, const qint64 value, const quint32 generation)
{
    const bool sameGeneration = !m_value.empty() && m_lastGeneration == generation;

    if (sameGeneration && dev < m_lastSeenDev) {
        dev = m_lastSeenDev;
    }

    m_received++;
    m_lastSeenPc = pc;
    m_lastSeenDev = dev;

    if (sameGeneration && m_value.back() == value) {
        return;
    }

    m_lastGeneration = generation;
    m_stored++;

    m_pc.push_back(pc);
    m_dev.push_back(dev);
    m_value.push_back(value);

    if (m_value.size() > m_capacity) {
        /* Срезаем четверть разом, чтобы не двигать массивы на каждый отсчёт. */
        dropOldest(std::max<size_t>(1, m_capacity / 4));
    }
}

void SignalSeries::dropOldest(const size_t count)
{
    const auto drop = static_cast<std::ptrdiff_t>(std::min(count, m_value.size()));

    m_pc.erase(m_pc.begin(), m_pc.begin() + drop);
    m_dev.erase(m_dev.begin(), m_dev.begin() + drop);
    m_value.erase(m_value.begin(), m_value.begin() + drop);
}

void SignalSeries::clear()
{
    const size_t capacity = m_capacity;

    *this = SignalSeries();
    m_capacity = capacity;
}

void SignalSeries::setCapacity(const size_t capacity)
{
    m_capacity = std::max<size_t>(1, capacity);
}

} // namespace um
