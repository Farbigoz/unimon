#pragma once

/* Поиск по значению сигнала: условие и проход по отсчётам. Без окна, для "Найти значение..." графика. */

#include "unimon/core/registry.h"
#include "unimon/core/trace.h"

#include <QString>

namespace um {

/*
 * Условие поиска по значению луча. Какие поля работают, зависит от вида сигнала:
 * enum - Equal и NotEqual с code; строка - Contains с text (без учёта регистра);
 * остальные - Equal, NotEqual, Less, Greater с number в показываемых единицах
 * (с масштабом и смещением, как Registry::toNumber).
 */
struct ValueQuery {
    enum class Op {
        Equal,
        NotEqual,
        Less,
        Greater,
        Contains,
    };

    Op op = Op::Equal;
    double number = 0.0;
    qint64 code = 0;
    QString text;
};

/* Выполнено ли условие для сохранённого значения value сигнала signal. */
bool valueMatches(const SignalInfo &signal, const ValueQuery &query, qint64 value);

/*
 * Поиск начала отрезка, где условие выполнено. Начало отрезка - отсчёт, на котором
 * условие стало выполняться: первый отсчёт сигнала или эпохи устройства, либо
 * отсчёт после невыполненного. forward - первое такое начало позже from (не раньше,
 * если inclusive), иначе - последнее раньше from (не позже, если inclusive).
 * Проход по отсчётам линейный: это ответ на действие пользователя, а не кадр.
 */
bool findValueStart(const TraceReader &reader, const SignalInfo &signal, const ValueQuery &query, TimeUs from,
                    bool forward, bool inclusive, TimeUs &found);

} // namespace um
