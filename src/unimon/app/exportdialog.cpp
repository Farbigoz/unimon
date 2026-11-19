#include "unimon/app/exportdialog.h"

#include "unimon/core/timeformat.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QVBoxLayout>

namespace um {

namespace {

/* Отрезок оси для подписи: "12.345 – 15.000 (2.65 с)". */
QString spanText(const TimeUs from, const TimeUs to)
{
    return QStringLiteral("%1 – %2 (%3)").arg(formatAxisTime(from, 1000), formatAxisTime(to, 1000), formatDuration(to - from));
}

void selectData(QComboBox *combo, const QVariant &data)
{
    const int index = combo->findData(data);

    if (index >= 0) {
        combo->setCurrentIndex(index);
    }
}

} // namespace

ExportDialog::ExportDialog(const Context &context, const ExportChoice &choice, QWidget *parent)
    : QDialog(parent), m_context(context), m_choice(choice)
{
    setWindowTitle(QStringLiteral("Экспорт в CSV"));
    setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);

    /* Что выгружать. */
    auto *scopeBox = new QGroupBox(QStringLiteral("Сигналы"));
    auto *scopeLayout = new QVBoxLayout(scopeBox);
    auto *scopeGroup = new QButtonGroup(this);

    m_scopePlot = new QRadioButton(QStringLiteral("Лучи текущего графика (%1)").arg(context.plotSignals.size()));
    m_scopeTree = new QRadioButton(QStringLiteral("Выделенные в дереве сигналов (%1)").arg(context.treeSignals.size()));
    m_scopeAll = new QRadioButton(QStringLiteral("Все сигналы захвата (%1)").arg(context.allSignals.size()));
    m_scopePlot->setObjectName(QStringLiteral("exportSignalsPlot"));
    m_scopeTree->setObjectName(QStringLiteral("exportSignalsTree"));
    m_scopeAll->setObjectName(QStringLiteral("exportSignalsAll"));
    m_scopePlot->setEnabled(!context.plotSignals.isEmpty());
    m_scopeTree->setEnabled(!context.treeSignals.isEmpty());
    m_scopeAll->setEnabled(!context.allSignals.isEmpty());

    for (QRadioButton *b : {m_scopePlot, m_scopeTree, m_scopeAll}) {
        scopeGroup->addButton(b);
        scopeLayout->addWidget(b);
    }

    /* За какой участок. */
    auto *rangeBox = new QGroupBox(QStringLiteral("Участок"));
    auto *rangeLayout = new QVBoxLayout(rangeBox);
    auto *rangeGroup = new QButtonGroup(this);
    const TimeUs x1 = qMin(context.x1, context.x2);
    const TimeUs x2 = qMax(context.x1, context.x2);

    m_rangeAll = new QRadioButton(QStringLiteral("Весь захват"));
    m_rangeCursors = new QRadioButton(context.cursors ? QStringLiteral("Между курсорами X1–X2: %1").arg(spanText(x1, x2))
                                                      : QStringLiteral("Между курсорами X1–X2 (курсоры не поставлены)"));
    m_rangeWindow = new QRadioButton(QStringLiteral("Видимое окно графика: %1").arg(spanText(context.windowFrom, context.windowTo)));
    m_rangeAll->setObjectName(QStringLiteral("exportRangeAll"));
    m_rangeCursors->setObjectName(QStringLiteral("exportRangeCursors"));
    m_rangeWindow->setObjectName(QStringLiteral("exportRangeWindow"));
    m_rangeCursors->setEnabled(context.cursors);

    for (QRadioButton *b : {m_rangeAll, m_rangeCursors, m_rangeWindow}) {
        rangeGroup->addButton(b);
        rangeLayout->addWidget(b);
    }

    /* В каком виде. */
    auto *formatBox = new QGroupBox(QStringLiteral("Вид"));
    auto *form = new QFormLayout(formatBox);

    m_form = new QComboBox;
    m_form->setObjectName(QStringLiteral("exportForm"));
    m_form->addItem(QStringLiteral("Широкая: колонка на сигнал, строка на смену (для Excel)"), int(CsvForm::Wide));
    m_form->addItem(QStringLiteral("Длинная: время; сигнал; значение (для pandas, большие объёмы)"), int(CsvForm::Long));
    selectData(m_form, int(choice.form));

    m_time = new QComboBox;
    m_time->setObjectName(QStringLiteral("exportTime"));
    m_time->addItem(QStringLiteral("От начала захвата, с"), int(CsvTime::Elapsed));
    m_time->addItem(QStringLiteral("Время суток"), int(CsvTime::Wall));
    m_time->addItem(QStringLiteral("Оба столбца"), int(CsvTime::Both));
    selectData(m_time, int(choice.time));

    auto *mode = new QLabel(context.mode == TimeMode::Device ? QStringLiteral("время устройств (как на графике)")
                                                              : QStringLiteral("время ПК (как на графике)"));

    mode->setObjectName(QStringLiteral("exportTimeMode"));

    m_raw = new QCheckBox(QStringLiteral("Добавить сырое число (без масштаба)"));
    m_raw->setObjectName(QStringLiteral("exportRaw"));
    m_raw->setChecked(choice.raw);

    m_separator = new QComboBox;
    m_separator->setObjectName(QStringLiteral("exportSeparator"));
    m_separator->addItem(QStringLiteral("; (точка с запятой)"), QChar(QLatin1Char(';')));
    m_separator->addItem(QStringLiteral(", (запятая)"), QChar(QLatin1Char(',')));
    m_separator->addItem(QStringLiteral("табуляция"), QChar(QLatin1Char('\t')));
    selectData(m_separator, choice.separator);

    m_decimal = new QComboBox;
    m_decimal->setObjectName(QStringLiteral("exportDecimal"));
    m_decimal->addItem(QStringLiteral(", (запятая)"), QChar(QLatin1Char(',')));
    m_decimal->addItem(QStringLiteral(". (точка)"), QChar(QLatin1Char('.')));
    selectData(m_decimal, choice.decimal);

    m_bom = new QCheckBox(QStringLiteral("UTF-8 с BOM (Excel тогда верно читает русские буквы)"));
    m_bom->setObjectName(QStringLiteral("exportBom"));
    m_bom->setChecked(choice.bom);

    form->addRow(QStringLiteral("Форма:"), m_form);
    form->addRow(QStringLiteral("Время:"), m_time);
    form->addRow(QStringLiteral("Режим времени:"), mode);
    form->addRow(QStringLiteral("Значение:"), m_raw);
    form->addRow(QStringLiteral("Разделитель:"), m_separator);
    form->addRow(QStringLiteral("Десятичный знак:"), m_decimal);
    form->addRow(QStringLiteral("Кодировка:"), m_bom);

    /* Запятая не может быть сразу разделителем и десятичным знаком: второй выбор уступает. */
    connect(m_separator, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        if (m_separator->currentData() == m_decimal->currentData()) {
            selectData(m_decimal, QChar(QLatin1Char('.')));
        }
    });
    connect(m_decimal, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        if (m_separator->currentData() == m_decimal->currentData()) {
            selectData(m_separator, QChar(QLatin1Char(';')));
        }
    });

    m_buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    m_buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Экспорт…"));
    m_buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("Отмена"));
    connect(m_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(scopeGroup, QOverload<QAbstractButton *>::of(&QButtonGroup::buttonClicked), this, &ExportDialog::updateOk);

    auto *layout = new QVBoxLayout(this);

    layout->addWidget(scopeBox);
    layout->addWidget(rangeBox);
    layout->addWidget(formatBox);
    layout->addWidget(m_buttons);

    /* По умолчанию - лучи графика за весь захват; без лучей - выделенное в дереве, иначе всё. */
    if (!context.plotSignals.isEmpty()) {
        setScope(Scope::Plot);
    } else if (!context.treeSignals.isEmpty()) {
        setScope(Scope::Tree);
    } else {
        setScope(Scope::All);
    }

    setRange(Range::All);
}

ExportDialog::Scope ExportDialog::scope() const
{
    if (m_scopeTree->isChecked()) {
        return Scope::Tree;
    }

    return m_scopeAll->isChecked() ? Scope::All : Scope::Plot;
}

void ExportDialog::setScope(const Scope scope)
{
    switch (scope) {
    case Scope::Plot:
        m_scopePlot->setChecked(true);
        break;
    case Scope::Tree:
        m_scopeTree->setChecked(true);
        break;
    case Scope::All:
        m_scopeAll->setChecked(true);
        break;
    }

    updateOk();
}

ExportDialog::Range ExportDialog::range() const
{
    if (m_rangeCursors->isChecked()) {
        return Range::Cursors;
    }

    return m_rangeWindow->isChecked() ? Range::Window : Range::All;
}

void ExportDialog::setRange(const Range range)
{
    /* Без курсоров участка X1–X2 нет. */
    if (range == Range::Cursors && m_context.cursors) {
        m_rangeCursors->setChecked(true);
    } else if (range == Range::Window) {
        m_rangeWindow->setChecked(true);
    } else {
        m_rangeAll->setChecked(true);
    }
}

QStringList ExportDialog::signalPaths() const
{
    switch (scope()) {
    case Scope::Plot:
        return m_context.plotSignals;
    case Scope::Tree:
        return m_context.treeSignals;
    case Scope::All:
        break;
    }

    return m_context.allSignals;
}

CsvExportOptions ExportDialog::options() const
{
    CsvExportOptions o;
    const ExportChoice c = choice();

    o.signalPaths = signalPaths();
    o.timeMode = m_context.mode;
    o.form = c.form;
    o.time = c.time;
    o.raw = c.raw;
    o.separator = c.separator;
    o.decimal = c.decimal;
    o.bom = c.bom;

    switch (range()) {
    case Range::All:
        break;
    case Range::Cursors:
        o.from = qMin(m_context.x1, m_context.x2);
        o.to = qMax(m_context.x1, m_context.x2);
        break;
    case Range::Window:
        o.from = m_context.windowFrom;
        o.to = m_context.windowTo;
        break;
    }

    return o;
}

ExportChoice ExportDialog::choice() const
{
    ExportChoice c = m_choice;

    c.form = static_cast<CsvForm>(m_form->currentData().toInt());
    c.time = static_cast<CsvTime>(m_time->currentData().toInt());
    c.raw = m_raw->isChecked();
    c.separator = m_separator->currentData().toChar();
    c.decimal = m_decimal->currentData().toChar();
    c.bom = m_bom->isChecked();

    return c;
}

void ExportDialog::updateOk()
{
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(!signalPaths().isEmpty());
}

} // namespace um
