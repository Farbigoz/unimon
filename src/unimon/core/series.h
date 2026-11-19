#pragma once

/*
 * История одного сигнала: отсчёты хранятся только при смене значения.
 *
 * У отсчёта две метки времени (ПК и устройства), чтобы ось времени можно было
 * переключать на уже записанных данных. Поколение (см. DeviceClock) запрещает
 * склейку через границу сегмента: первый отсчёт после разрыва пишется всегда.
 */

#include "unimon/core/timebase.h"

#include <limits>
#include <vector>

namespace um {

class SignalSeries
{
public:
    /*
     * Новый отсчёт. Сохраняется только смена значения: повтор того же значения
     * в историю не идёт, каким бы ни было его время. Часовой захват хранит
     * изменения, а не все пришедшие записи.
     *
     * Время устройства внутри поколения не убывает: отсчёт, пришедший с меньшим
     * временем, чем предыдущий, ставится на время предыдущего (чтение истории
     * ищет по времени делением пополам).
     */
    void append(TimeUs pc, TimeUs dev, qint64 value, quint32 generation);

    /* Стирает историю и счётчики; предел числа отсчётов остаётся. */
    void clear();

    int size() const { return static_cast<int>(m_value.size()); }
    bool isEmpty() const { return m_value.empty(); }

    TimeUs pcAt(const int i) const { return m_pc[static_cast<size_t>(i)]; }
    TimeUs devAt(const int i) const { return m_dev[static_cast<size_t>(i)]; }
    qint64 valueAt(const int i) const { return m_value[static_cast<size_t>(i)]; }

    qint64 lastValue() const { return m_value.back(); }

    /* Последний приём сигнала, в том числе с прежним значением. */
    TimeUs lastSeenPc() const { return m_lastSeenPc; }
    TimeUs lastSeenDev() const { return m_lastSeenDev; }

    /* Сколько раз сигнал был принят и сколько из них сохранено. */
    quint64 received() const { return m_received; }
    quint64 stored() const { return m_stored; }

    /* Сколько сохранённых отсчётов уже выброшено из начала истории. */
    quint64 dropped() const { return m_stored - m_value.size(); }

    /*
     * Собственный предел числа хранимых отсчётов; при превышении отбрасываются
     * самые старые. По умолчанию предела нет: объём всей истории ограничивает
     * реестр (Registry::setHistoryBudget), а не отдельный сигнал.
     */
    void setCapacity(size_t capacity);

    /* Выбрасывает count самых старых отсчётов (не больше, чем есть). */
    void dropOldest(size_t count);

    /*
     * Всё, от чего зависит дальнейшее пополнение истории: последний отсчёт
     * (значение, метки времени и поколение), последний приём и счётчики. История
     * с таким хвостом пополняется дальше в точности как эта (контрольная точка
     * индекса части, см. unimon/io/partindex.h).
     */
    struct Tail {
        bool hasLast = false; // история не пуста
        TimeUs pc = 0;        // последний отсчёт
        TimeUs dev = 0;
        qint64 value = 0;
        quint32 generation = 0;
        TimeUs lastSeenPc = 0;
        TimeUs lastSeenDev = 0;
        quint64 received = 0;
        quint64 stored = 0;

        /* Сдвигает времена ПК на delta (другое начало оси). */
        void shift(TimeUs delta);

        bool operator==(const Tail &o) const;
        bool operator!=(const Tail &o) const { return !(*this == o); }
    };

    Tail tail() const;

    /*
     * История из одного последнего отсчёта хвоста (или пустая) с его счётчиками:
     * выброшенными считаются все прежние сохранённые отсчёты. Предел числа
     * отсчётов остаётся.
     */
    void restoreTail(const Tail &tail);

private:
    std::vector<TimeUs> m_pc;
    std::vector<TimeUs> m_dev;
    std::vector<qint64> m_value;

    quint32 m_lastGeneration = 0;
    TimeUs m_lastSeenPc = 0;
    TimeUs m_lastSeenDev = 0;
    quint64 m_received = 0;
    quint64 m_stored = 0;
    size_t m_capacity = std::numeric_limits<size_t>::max();
};

} // namespace um
