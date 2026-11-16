#pragma once

#include <QtGlobal>

namespace um {

/* Время в микросекундах. Общая ось - монотонные часы ПК от запуска программы. */
using TimeUs = qint64;

/* Монотонное время ПК. Можно звать из любого потока. */
TimeUs monoNowUs();

} // namespace um
