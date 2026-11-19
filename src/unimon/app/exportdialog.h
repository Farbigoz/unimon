#pragma once

/*
 * Диалог "Экспорт в CSV": что выгружать, за какой участок и в каком виде.
 *
 * Сам ничего не пишет: options() отдаёт настройки для exportCsvFile
 * (core/csvexport.h), choice() - то, что запоминается до следующего раза.
 *
 * Сигналы: лучи текущего графика (по умолчанию), выделенные в дереве сигналов
 * или все сигналы захвата. Участок: весь захват (по умолчанию), между курсорами
 * X1 и X2 (только когда стоят оба) или видимое окно графика. Режим времени -
 * как на графике; диалог его только показывает.
 *
 * Элементы названы для тестов: exportSignalsPlot, exportSignalsTree,
 * exportSignalsAll, exportRangeAll, exportRangeCursors, exportRangeWindow,
 * exportForm, exportTime, exportRaw, exportSeparator, exportDecimal, exportBom,
 * exportTimeMode.
 */

#include "unimon/app/workspace.h"

#include <QDialog>

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QRadioButton;

namespace um {

class ExportDialog : public QDialog
{
    Q_OBJECT

public:
    enum class Scope {
        Plot,
        Tree,
        All,
    };

    enum class Range {
        All,
        Cursors,
        Window,
    };

    /* Что известно окну на момент экспорта. */
    struct Context {
        QStringList plotSignals; // лучи текущего графика, которые есть в захвате
        QStringList treeSignals; // выделенные в дереве
        QStringList allSignals;
        bool cursors = false; // стоят оба курсора
        TimeUs x1 = 0;
        TimeUs x2 = 0;
        TimeUs windowFrom = 0; // видимое окно графика
        TimeUs windowTo = 0;
        TimeMode mode = TimeMode::Device;
    };

    ExportDialog(const Context &context, const ExportChoice &choice, QWidget *parent = nullptr);

    Scope scope() const;
    void setScope(Scope scope);

    Range range() const;
    void setRange(Range range);

    /* Выбранные сигналы в порядке выгрузки. */
    QStringList signalPaths() const;

    CsvExportOptions options() const;

    /* Как выгружать - для запоминания; каталог остаётся прежним. */
    ExportChoice choice() const;

private:
    void updateOk();

    Context m_context;
    ExportChoice m_choice;
    QRadioButton *m_scopePlot;
    QRadioButton *m_scopeTree;
    QRadioButton *m_scopeAll;
    QRadioButton *m_rangeAll;
    QRadioButton *m_rangeCursors;
    QRadioButton *m_rangeWindow;
    QComboBox *m_form;
    QComboBox *m_time;
    QCheckBox *m_raw;
    QComboBox *m_separator;
    QComboBox *m_decimal;
    QCheckBox *m_bom;
    QDialogButtonBox *m_buttons;
};

} // namespace um
