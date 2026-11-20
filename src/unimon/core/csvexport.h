#pragma once

/*
 * Экспорт истории сигналов в CSV: для Excel, pandas и своих скриптов.
 *
 * Две формы:
 *   широкая (CsvForm::Wide) - строка на каждый момент, когда меняется хоть один
 *     из выбранных сигналов, колонка на сигнал; значение держится (протягивается
 *     вперёд), пока сигнал не сменится. Для Excel.
 *   длинная (CsvForm::Long) - строка на каждую смену: время, сигнал, значение,
 *     единица; смены всех сигналов идут вперемешку по времени. Для pandas и
 *     больших объёмов.
 *
 * Время - на общей оси в выбранном режиме (TimeMode, как на графике); колонки
 * времени: секунды от начала захвата (шесть знаков после запятой - ровно
 * микросекунды) и/или время суток по часам ПК "2026-11-19 14:32:05,123"
 * (местное время, Registry::originWallMs(); дробь через выбранный десятичный знак).
 *
 * Значение - то, что показывает экран, но без единицы: единица у широкой формы в
 * заголовке колонки ("2A/CH/ADC, mV"), у длинной - в своей колонке. Числа пишутся
 * числами (с масштабом и смещением, с выбранным десятичным знаком), чтобы Excel
 * мог с ними считать; перечисления - именем из словаря ("?5", если имени нет),
 * строки - текстом, целые в hex и bin - как на экране ("0x1F"). По выбору рядом
 * пишется сырое сохранённое число (без масштаба; у строк пусто).
 *
 * Значение известно по правилам core/trace.h: держится до следующего отсчёта той
 * же эпохи устройства, а последнее значение эпохи - до конца её приёма. После
 * перезапуска устройства значение неизвестно до первого отсчёта новой эпохи;
 * неизвестное значение - пустая ячейка. Перерывы приёма внутри эпохи значение не
 * обрывают.
 *
 * Участок [from, to], обе границы включены. Если from задан, первой идёт строка
 * (у длинной формы - по строке на сигнал) на момент from с состоянием на этот
 * момент: файл понятен сам по себе. Без границ - весь захват, от первой смены.
 *
 * Пишется потоком: память не зависит от объёма, работа - O(смен * число колонок)
 * у широкой формы и O(смен * log сигналов) у длинной.
 *
 * Работать можно только из потока, которому принадлежит реестр. Если progress
 * обрабатывает события (окно с полосой хода), реестр может пополняться и во время
 * экспорта: пишется то, что было принято к его началу. Сбрасывать реестр и
 * обрезать историю (Registry::trimHistory) во время экспорта нельзя - вызывающий
 * следит за этим сам (см. historyTrimmed()) и отменяет экспорт.
 */

#include "unimon/core/registry.h"
#include "unimon/core/trace.h"

#include <QChar>
#include <QString>
#include <QStringList>

#include <functional>
#include <limits>

class QIODevice;

namespace um {

enum class CsvForm {
    Wide,
    Long,
};

/* Колонки времени. */
enum class CsvTime {
    Elapsed, // секунды от начала захвата
    Wall,    // время суток по часам ПК
    Both,
};

struct CsvExportOptions {
    /* Граница участка "без ограничения". */
    static constexpr TimeUs kUnbounded = std::numeric_limits<TimeUs>::max();

    QStringList signalPaths; // в порядке колонок; повторы пропускаются

    TimeUs from = -kUnbounded; // мкс на общей оси; -kUnbounded - с начала захвата
    TimeUs to = kUnbounded;    // kUnbounded - до конца

    TimeMode timeMode = TimeMode::Device;
    CsvForm form = CsvForm::Wide;
    CsvTime time = CsvTime::Elapsed;
    bool raw = false; // ещё и сырое сохранённое число

    QChar separator = QLatin1Char(';'); // ';', ',' или '\t'
    QChar decimal = QLatin1Char(',');   // ',' или '.'
    bool bom = true;                    // UTF-8 с меткой порядка байтов: Excel тогда не путает кодировку

    /*
     * Продолжение уже начатого файла (экспорт большого архива кусками, см.
     * ArchiveReader::exportCsv): без BOM и заголовка, строки на момент from нет -
     * пишутся только смены позже from, а значения на from служат началом
     * протяжки. Куски [from, to] подряд дают тот же файл, что один экспорт.
     */
    bool continuation = false;

    bool hasFrom() const { return from != -kUnbounded; }
    bool hasTo() const { return to != kUnbounded; }
};

struct CsvExportResult {
    bool ok = false;
    bool cancelled = false; // отменено через progress
    qint64 rows = 0;        // строк данных, без заголовка
    QString error;          // текст для человека, если !ok и не отменено
};

/*
 * Ход экспорта: done из total смен обработано. Зовётся не чаще чем раз на
 * несколько десятков тысяч смен и в конце; вернуть false - отменить.
 */
using CsvProgress = std::function<bool(qint64 done, qint64 total)>;

/*
 * Пишет CSV в открытое на запись устройство. При отмене или ошибке в устройстве
 * остаётся начало файла: чтобы его не было, пишите через exportCsvFile().
 */
CsvExportResult exportCsv(const Registry &registry, const CsvExportOptions &options, QIODevice *out,
                          const CsvProgress &progress = CsvProgress());

/*
 * То же в файл. Пишется через QSaveFile: при отмене или ошибке файла нет (прежний
 * файл с этим именем остаётся как был).
 */
CsvExportResult exportCsvFile(const Registry &registry, const CsvExportOptions &options, const QString &path,
                              const CsvProgress &progress = CsvProgress());

} // namespace um
