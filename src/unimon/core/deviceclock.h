#pragma once

/*
 * Часы одного устройства и их привязка к общей оси времени.
 *
 * У каждого отсчёта две метки: время ПК (момент приёма) и время устройства
 * (из пакета). Общая ось - время ПК. Чтобы показать отсчёт "по времени
 * устройства", к его метке прибавляется сдвиг эпохи: tDev + offset.
 *
 * Эпоха - работа устройства от включения до перезапуска; сдвиг у эпохи один.
 * Это наименьшее (tPc - tDev): пакет с наименьшей задержкой доставки. Кварц
 * устройства уходит относительно часов ПК, поэтому сдвиг понемногу подстраивается
 * - иначе за часы работы свежие данные отъехали бы от текущего момента. Вниз он
 * идёт сразу, вверх - только если так показали все пакеты за driftWindow, и не
 * быстрее maxDriftPpm; задержавшаяся пачка пакетов его не трогает. Подстройка
 * сдвигает эпоху целиком: интервалы внутри устройства остаются точными, а
 * совмещение с другими устройствами точнее всего у текущего момента.
 *
 * Сегмент - непрерывный приём внутри эпохи: долгое молчание начинает новый
 * сегмент с тем же сдвигом. Между сегментами значения сигналов неизвестны.
 *
 * Перезапуск распознаётся по времени устройства:
 *   1) оно ушло назад (время устройства - 64-битные микросекунды от включения,
 *      не переполняется, поэтому любой откат больше допуска - перезапуск);
 *   2) оно устойчиво перестало сходиться с часами ПК - так ловится перезапуск,
 *      за время которого пакеты терялись дольше, чем устройство прожило до него.
 * Второй признак подтверждается только спустя suspectHold: пачка пакетов,
 * задержанная на ПК, выглядит так же, но расхождение у неё тут же проходит.
 */

#include "unimon/core/timebase.h"

#include <QVector>

namespace um {

struct ClockSegment {
    TimeUs startPc = 0;
    TimeUs endPc = 0;
    TimeUs startDev = 0;
    TimeUs endDev = 0;
    TimeUs offset = 0; // tDev + offset = положение на общей оси
    quint32 epoch = 0;

    bool operator==(const ClockSegment &o) const
    {
        return startPc == o.startPc && endPc == o.endPc && startDev == o.startDev && endDev == o.endDev
               && offset == o.offset && epoch == o.epoch;
    }

    bool operator!=(const ClockSegment &o) const { return !(*this == o); }
};

class DeviceClock
{
public:
    struct Config {
        TimeUs backwardTolerance = 100000; // допуск на перестановку пакетов
        TimeUs mismatch = 1500000;         // расхождение часов, с которого подозревается перезапуск
        TimeUs suspectHold = 1000000;      // сколько расхождение должно продержаться
        TimeUs silence = 3000000;          // молчание, после которого начинается новый сегмент
        TimeUs driftWindow = 2000000;      // за сколько набирается уверенность, что сдвиг пора увеличить
        int maxDriftPpm = 200;             // предел скорости, с которой сдвиг растёт вслед за кварцем
    };

    struct Stamp {
        TimeUs dev = 0;          // время отправки пакета по часам устройства, мкс
        quint32 generation = 0;  // меняется, когда отсчёт нельзя склеивать с предыдущим
        bool restarted = false;  // этим пакетом началась новая эпоха
    };

    DeviceClock() = default;
    explicit DeviceClock(const Config &config) : m_cfg(config) {}

    /* Вызывается на каждый пакет устройства; devUs - время отправки из пакета, мкс от включения. */
    Stamp feed(TimeUs pc, TimeUs devUs);

    const QVector<ClockSegment> &segments() const { return m_segments; }

    /* Номер сегмента, в который попадает отсчёт с таким временем приёма, или -1. */
    int segmentAt(TimeUs pc) const;

    /* Положение отсчёта на общей оси в режиме "время устройства". */
    TimeUs toAxis(TimeUs pc, TimeUs dev) const;

    /* Сколько раз устройство перезапускалось за время наблюдения. */
    quint32 restarts() const { return m_segments.isEmpty() ? 0 : m_segments.last().epoch; }

    TimeUs lastPc() const { return m_lastPc; }
    TimeUs lastDev() const { return m_curDev; }

    /*
     * Состояние часов, с которого разбор можно продолжить в других часах
     * (контрольная точка индекса части, см. unimon/io/partindex.h): дальше они
     * ведут себя в точности как эти. Из сегментов в состояние входит только
     * хвост, который ещё может меняться: последний сегмент, а пока подозревается
     * перезапуск - и сегменты от предшествующего подозрительному. Прежние
     * сегменты для продолжения не нужны (подстройка сдвига эпохи меняет и их,
     * но это прошлое до контрольной точки).
     */
    struct State {
        QVector<ClockSegment> segments; // хвост сегментов
        quint32 generation = 0;
        quint32 nextEpoch = 0;
        TimeUs lastPc = 0;
        TimeUs lastDev = 0;
        TimeUs curDev = 0;
        TimeUs track = 0;
        TimeUs windowStart = 0;
        TimeUs windowMin = 0;
        bool suspect = false;
        int suspectSegment = -1; // номер в segments; -1 - подозрения нет
        TimeUs suspectPc = 0;
        TimeUs suspectMinOffset = 0;

        /* Сдвигает всё, что отсчитано по часам ПК, на delta (другое начало оси). */
        void shift(TimeUs delta);

        bool operator==(const State &o) const;
        bool operator!=(const State &o) const { return !(*this == o); }
    };

    State saveState() const;

    /* Часы становятся такими, какими были при saveState; настройки (Config) остаются свои. */
    void restoreState(const State &state);

private:
    void startEpoch(TimeUs pc, TimeUs dev);
    void setEpochOffset(quint32 epoch, TimeUs offset);

    Config m_cfg;
    QVector<ClockSegment> m_segments;

    quint32 m_generation = 0;
    quint32 m_nextEpoch = 0;

    TimeUs m_lastPc = 0;   // время приёма последнего пакета
    TimeUs m_lastDev = 0;  // наибольшее время устройства в эпохе

    TimeUs m_curDev = 0;   // время отправки текущего пакета

    void resetDriftWindow(TimeUs pc);
    void followDrift(TimeUs pc, TimeUs offset);

    TimeUs m_track = 0;       // следящая оценка (tPc - tDev), по ней ищется расхождение
    TimeUs m_windowStart = 0; // окно подстройки сдвига: начало и наименьшее (tPc - tDev) в нём
    TimeUs m_windowMin = 0;

    bool m_suspect = false;
    int m_suspectSegment = -1;
    TimeUs m_suspectPc = 0;
    TimeUs m_suspectMinOffset = 0;
};

} // namespace um
