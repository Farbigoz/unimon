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

void SignalSeries::Tail::shift(const TimeUs delta)
{
    if (hasLast) {
        pc += delta;
    }

    if (received > 0) {
        lastSeenPc += delta;
    }
}

bool SignalSeries::Tail::operator==(const Tail &o) const
{
    return hasLast == o.hasLast && pc == o.pc && dev == o.dev && value == o.value && generation == o.generation
           && lastSeenPc == o.lastSeenPc && lastSeenDev == o.lastSeenDev && received == o.received
           && stored == o.stored;
}

SignalSeries::Tail SignalSeries::tail() const
{
    Tail t;

    t.hasLast = !m_value.empty();

    if (t.hasLast) {
        t.pc = m_pc.back();
        t.dev = m_dev.back();
        t.value = m_value.back();
        t.generation = m_lastGeneration;
    }

    t.lastSeenPc = m_lastSeenPc;
    t.lastSeenDev = m_lastSeenDev;
    t.received = m_received;
    t.stored = m_stored;

    return t;
}

void SignalSeries::restoreTail(const Tail &tail)
{
    clear();

    if (tail.hasLast) {
        m_pc.push_back(tail.pc);
        m_dev.push_back(tail.dev);
        m_value.push_back(tail.value);
        m_lastGeneration = tail.generation;
    }

    m_lastSeenPc = tail.lastSeenPc;
    m_lastSeenDev = tail.lastSeenDev;
    m_received = tail.received;
    m_stored = qMax<quint64>(tail.stored, m_value.size());
}

} // namespace um
