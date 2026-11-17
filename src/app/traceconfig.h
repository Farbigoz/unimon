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
    QString group; // своя группа луча на графике; пусто - луч вне групп
};

inline bool operator==(const TraceConfig &a, const TraceConfig &b)
{
    return a.path == b.path && a.style == b.style && a.color == b.color && a.group == b.group;
}

/* Своя группа лучей графика. Порядок групп - порядок в списке; группа может быть пустой. */
struct GroupConfig {
    QString name;
    bool collapsed = false;
};

inline bool operator==(const GroupConfig &a, const GroupConfig &b)
{
    return a.name == b.name && a.collapsed == b.collapsed;
}

} // namespace um
