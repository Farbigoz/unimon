#pragma once

/* Описание луча: то, что о нём сохраняется в рабочем пространстве. */

#include <QString>

namespace um {

enum class TraceStyle {
    Auto,   // бит - импульсами, всё остальное - состояниями
    Bit,    // импульсы: ноль и не ноль
    State,  // полосы с подписанным значением
    Analog, // ступенчатая кривая
};

struct TraceConfig {
    QString path; // путь сигнала "устройство/группа/поле"
    TraceStyle style = TraceStyle::Auto;
    int color = 0; // номер цвета в палитре лучей; закреплён за лучом
};

inline bool operator==(const TraceConfig &a, const TraceConfig &b)
{
    return a.path == b.path && a.style == b.style && a.color == b.color;
}

} // namespace um
