#pragma once

/*
 * Иконки кнопок. Рисуются кодом, без файлов: одинаково выглядят под Qt 5 и Qt 6,
 * в светлой и тёмной теме (цвет линий берётся из палитры) и на экранах с
 * масштабом. У каждой иконки есть вид для выключенной кнопки.
 */

#include <QIcon>
#include <QPalette>

namespace um {

enum class Icon {
    Start,        // начать приём
    Stop,         // остановить приём
    Open,         // открыть файл
    Save,         // сохранить файл
    Clear,        // очистить захват
    AddPlot,      // новый график
    Follow,       // слежение за текущим моментом
    ZoomIn,
    ZoomOut,
    Fit,          // показать всё
    ClearCursors, // убрать курсоры
    Group,        // группировка лучей по устройству
};

QIcon icon(Icon which, const QPalette &palette);

} // namespace um
