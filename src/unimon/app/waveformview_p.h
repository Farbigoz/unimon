#pragma once

/*
 * Общее для файлов WaveformView (waveformview.cpp, waveformpaint.cpp, waveforminput.cpp,
 * waveformmenus.cpp, waveformmeasure.cpp): размеры, сроки, цвета темы и флажки меток.
 * Не для подключения снаружи.
 */

#include "unimon/app/archiveview.h"
#include "unimon/app/waveformview.h"

#include <QColor>
#include <QRect>
#include <QString>

namespace um {

namespace waveform {

constexpr int kRuler = 28;
constexpr int kMinNameWidth = 120; // уже колонку имён не сделать
constexpr int kMinPlotWidth = 150; // столько остаётся графику при самой широкой колонке
constexpr int kBorderGrip = 3;     // на столько пикселей от границы колонки её можно взять мышью
constexpr int kDefaultNameWidth = 280;
constexpr int kRowHeight = TraceLayout::kRowHeight;
constexpr int kSnapPx = 6;
constexpr int kGrabPx = 5;

/* Единиц у полосы прокрутки по времени: время в мкс в int не помещается, переводим через масштаб. */
constexpr int kScrollUnits = 1000000000;

/*
 * Кадр при слежении: около 60 в секунду, таймер точный. Грубый таймер Windows с
 * шагом 15.6 мс давал при 40 мс кадры через 31 и 47 мс, и окно ехало рывками
 * разной длины; при 25 кадрах в секунду и сами рывки были по 4 пикселя.
 */
constexpr int kFrameMs = 16;

/* Окно стоит, а данные идут: дорисовываем каждый третий кадр, 20 раз в секунду хватает. */
constexpr int kIdleFrameDivider = 3;

/* Перестановка лучей: с какого сдвига по вертикали луч считается взятым, и автопрокрутка у краёв. */
constexpr int kRowDragPx = 4;
constexpr int kAutoScrollMs = 30;
constexpr int kAutoScrollZone = 20;

/* Выделение участка уже стольких пикселей - скорее дрогнувшая рука, чем выбор масштаба. */
constexpr int kMinSelectPx = 5;

/* Флажок закладки на шкале: верхняя половина шкалы, подпись не шире этого. */
constexpr int kFlagHeight = 13;
constexpr int kFlagMaxWidth = 160;

/* Сколько устройство может молчать, оставаясь "живым": столько же, сколько в DeviceClock до нового сегмента. */
constexpr TimeUs kHoldUs = 3000000;

/* Насколько "сейчас" может обгонять конец приёма живого устройства из-за задержки доставки. */
constexpr TimeUs kEdgeSlackUs = 500000;

/* Значение так, как оно пишется внутри полосы: имя из словаря без числа в скобках. */
QString shortValue(const SignalInfo &signal, qint64 value);

} // namespace waveform

/* Цвета одной темы графика. */
struct WaveformView::Colors {
    QColor background;
    QColor panel;
    QColor header;
    QColor selected;
    QColor grid;
    QColor text;
    QColor dim;
    QColor gap;
    QColor restart;
    QColor cursor[2];
    QColor cursorText;
    QColor dropLine;
    QColor hoverLine;
    QColor selection;
    QColor mark;
    QColor markText;
    QColor agentMark; // метки агента
    const QColor *palette;
};

/*
 * Что показывает окно графика у большого архива: разрешение сводки и часть окна,
 * которую покрывает подробный участок ([detailFrom, detailTo), пусто - нет).
 */
struct WaveformView::ArchiveFrame {
    bool active = false;
    TimeUs resolution = 0;
    bool detail = false;
    TimeUs detailFrom = 0;
    TimeUs detailTo = 0;
    bool summary = false; // часть архива в окне рисуется по сводке
    bool loading = false;
};

/* Флажок метки на шкале (по одному на видимую метку в окне, index - номер в marks()->marks()). */
struct WaveformView::Flag {
    int index = -1;
    int id = 0;
    int x = 0;
    int x2 = 0; // правый край интервала на экране; у точки равен x
    bool interval = false;
    bool agent = false;
    bool startShown = true; // начало метки в окне (иначе флажок прижат к левому краю)
    bool endShown = true;
    QString signal;
    QRect plate;
    QString text;
};

} // namespace um
