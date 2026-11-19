#pragma once

/*
 * Окно графика на оси времени и разметка его шкалы. Только расчёт: ни рисования,
 * ни окна. Геометрия графика (левый край и ширина в пикселях) передаётся в вызовы,
 * её знает виджет.
 *
 * Шкала подписывается либо временем от начала захвата, либо реальным временем
 * (время суток по часам ПК, см. LabelClock); в обоих случаях деления стоят на
 * круглых значениях того, что подписано. Деление на полночь в реальном времени
 * подписано датой, а в строке статуса дата пишется, когда окно или захват
 * переходят через полночь. Если начало захвата по часам ПК неизвестно, шкала
 * подписывается временем от начала захвата, хотя реальное время и выбрано.
 * Масштаб для надписи (scaleText) - цена деления, то есть шаг подписанных
 * делений, и ширина окна.
 */

#include "unimon/core/timebase.h"
#include "unimon/core/timeformat.h"

#include <QRect>
#include <QString>
#include <QStringList>
#include <QVector>

class QFont;

namespace um {

/* Чем подписана шкала: временем от начала захвата или временем суток по часам ПК. */
struct LabelClock {
    bool wall = false;       // выбрано реальное время
    qint64 originWallMs = 0; // начало захвата по часам ПК, мс от эпохи; 0 - неизвестно

    /* Реальное время выбрано и известно: без начала захвата по часам ПК время суток не из чего получить. */
    bool active() const { return wall && originWallMs > 0; }

    /* Сдвиг "времени подписи" от оси: мкс от местной полуночи дня начала захвата; 0, если не active(). */
    TimeUs offset() const;

    /* Дата момента t на оси по часам ПК, "dd.MM". */
    QString date(TimeUs t) const;
};

/* Разметка шкалы в "времени подписи" u = t + offset: offset = 0, кроме режима реального времени. */
struct RulerScale {
    AxisTicks ticks;
    TimeUs offset = 0;
    bool valid = false; // деления можно рисовать: шаги известны и мелких делений не больше 4000
};

class TimeAxis
{
public:
    /* Пределы ширины окна: от 100 мкс до недели. */
    static constexpr TimeUs kMinSpan = 100;
    static constexpr TimeUs kMaxSpan = TimeUs(7) * 24 * 3600 * 1000000;

    static constexpr TimeUs kDayUs = TimeUs(24) * 3600 * 1000000;

    /* t, округлённое вниз до кратного step (и для отрицательных t). */
    static TimeUs floorTo(TimeUs t, TimeUs step);

    TimeUs start() const { return m_start; }
    TimeUs span() const { return m_span; }
    TimeUs end() const { return m_start + m_span; }
    TimeUs middle() const { return m_start + m_span / 2; }

    void setStart(TimeUs start) { m_start = start; }

    /* Ширина окна в пределах [kMinSpan, kMaxSpan]; начало остаётся на месте. */
    void setSpan(TimeUs span);

    /*
     * Ширина окна умножается на factor (< 1 - приближение) в тех же пределах; момент
     * anchor остаётся на том же месте экрана.
     */
    void zoomAround(TimeUs anchor, double factor);

    /*
     * Слежение: правый край окна - на моменте now, но окно не уходит левее нуля.
     * quantize (часы идут) - начало окна кратно длительности пикселя графика шириной
     * width (с округлением до микросекунды): от кадра к кадру картинка сдвигается на
     * целое число пикселей. Мельче микросекунды на пиксель квантовать нечем.
     */
    void followTo(TimeUs now, int width, bool quantize);

    /* Координата момента t на графике plot; далеко за краями прижата к краю с запасом в 16 пикселей. */
    double timeToX(TimeUs t, const QRect &plot) const;

    /* Момент под координатой x графика plot. */
    TimeUs xToTime(int x, const QRect &plot) const;

    /* Сколько времени занимают pixels пикселей графика шириной width (с округлением до микросекунды). */
    TimeUs pixelsToTime(int pixels, int width) const;

    /* Длительность пикселя графика шириной width, не меньше микросекунды. */
    TimeUs usPerPixel(int width) const;

    /*
     * Разметка шкалы для графика шириной width пикселей. В реальном времени подпись
     * длиннее: расстояние между делениями подбирается по ширине самой длинной подписи
     * шрифтом font.
     */
    RulerScale rulerScale(int width, const LabelClock &clock, const QFont &font) const;

    /* Времена подписанных делений scale в окне, по возрастанию. */
    QVector<TimeUs> majorTicks(const RulerScale &scale) const;

    /* Подписи тех же делений. */
    QStringList majorTickLabels(const RulerScale &scale, const LabelClock &clock) const;

    /* Подпись деления во "времени подписи" u (t + offset); деление на полночь - дата. */
    static QString tickLabel(TimeUs u, TimeUs majorStep, const LabelClock &clock);

    /*
     * Масштаб текстом: "100 мс/дел · окно 2 с". Цена деления - шаг подписанных делений;
     * единицы подбираются (мкс, мс, с, мин, ч), до трёх значащих цифр.
     */
    QString scaleText(const RulerScale &scale) const;

    /* Окно или захват (до момента now) переходят через полночь по часам ПК. */
    bool crossesMidnight(const LabelClock &clock, TimeUs now) const;

    /* Момент t для строки статуса с точностью step; в реальном времени через полночь - с датой. */
    QString statusTime(TimeUs t, TimeUs step, const LabelClock &clock, TimeUs now) const;

private:
    TimeUs m_start = 0;
    TimeUs m_span = 10000000;
};

} // namespace um
