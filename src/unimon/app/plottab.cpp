#include "unimon/app/plottab.h"

#include "unimon/app/icons.h"
#include "unimon/app/waveformview.h"

#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWhatsThis>

namespace um {

namespace {

/*
 * Кнопка-значок. Название действия остаётся текстом кнопки (его читают экранные
 * чтецы и показывает стиль "только текст") и первой строкой подсказки: по одному
 * значку действие не всегда угадаешь.
 */
QToolButton *makeButton(const QString &name, const QString &objectName, const QString &tip)
{
    auto *button = new QToolButton;

    button->setObjectName(objectName);
    button->setText(name);
    button->setToolTip(name + QLatin1Char('\n') + tip);
    button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    button->setAutoRaise(true);

    return button;
}

/*
 * Не короче любой надписи масштаба: по ней ширина надписи, чтобы она не прыгала.
 * В цене деления не больше трёх цифр, в ширине окна - трёх значащих (с точкой - четыре знака).
 */
const char *const kWidestScale = "500 мкс/дел · окно 99.9 мкс";

/*
 * Надпись масштаба шириной по самой длинной надписи. Метрики шрифта меняются после
 * создания: до показа они для основного монитора, а окно может открыться (или
 * переехать) на монитор с другим масштабом; шрифт или стиль могут сменить. Поэтому
 * ширина пересчитывается при показе и при каждой такой смене, а не один раз.
 */
class ScaleLabel : public QLabel
{
public:
    explicit ScaleLabel(const QString &text) : QLabel(text) { fitWidest(); }

protected:
    bool event(QEvent *event) override
    {
        switch (event->type()) {
        case QEvent::Show:
        case QEvent::FontChange:
        case QEvent::StyleChange:
        case QEvent::ScreenChangeInternal:
            fitWidest();
            break;
        default:
            break;
        }

        return QLabel::event(event);
    }

private:
    void fitWidest() { setMinimumWidth(fontMetrics().horizontalAdvance(QString::fromUtf8(kWidestScale)) + 8); }
};

} // namespace

PlotTab::PlotTab(Registry *registry, QWidget *parent) : QWidget(parent)
{
    m_view = new WaveformView(registry);

    m_follow = makeButton(QStringLiteral("Слежение"), QStringLiteral("followButton"),
                          QStringLiteral("Держать правый край на текущем моменте. Сдвиг мышью выключает слежение;\n"
                                         "данные при этом продолжают приниматься."));
    m_follow->setCheckable(true);
    m_follow->setChecked(m_view->follow());

    m_zoomIn = makeButton(QStringLiteral("Крупнее"), QStringLiteral("zoomInButton"),
                          QStringLiteral("Приблизить (колесо мыши над графиком)"));
    m_zoomOut = makeButton(QStringLiteral("Мельче"), QStringLiteral("zoomOutButton"),
                           QStringLiteral("Отдалить (колесо мыши над графиком)"));
    m_fit = makeButton(QStringLiteral("Показать всё"), QStringLiteral("fitButton"),
                       QStringLiteral("Вместить в окно всё принятое по лучам экрана"));
    m_clearCursors = makeButton(
        QStringLiteral("Убрать курсоры"), QStringLiteral("clearCursorsButton"),
        QStringLiteral("Курсоры X1 и X2 ставятся правой кнопкой мыши по очереди или кнопкой мыши по шкале\n"
                       "времени (левая - X1, правая - X2); поставленный курсор можно перетащить."));
    m_group = makeButton(QStringLiteral("Разложить по устройствам (свои группы на это время не показываются)"), QStringLiteral("groupButton"),
                         QStringLiteral("Лучи одного устройства подряд под заголовком с его именем;\n"
                                        "щелчок по заголовку сворачивает группу."));
    m_group->setCheckable(true);
    m_group->setChecked(m_view->grouped());
    updateIcons();

    /*
     * Управление мышью и клавишами не угадать: справка всегда под рукой - в
     * подсказке при наведении и по щелчку (до следующего щелчка, мышь можно двигать).
     */
    m_help = new QToolButton;
    m_help->setObjectName(QStringLiteral("helpButton"));
    m_help->setText(QStringLiteral("?"));
    m_help->setAutoRaise(true);
    m_help->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_help->setToolTip(QStringLiteral("Управление графиком\n\n") + WaveformView::helpText());

    /* Масштаб: цена деления шкалы и ширина окна. Ширина по самой длинной надписи (ScaleLabel), чтобы соседи не ездили. */
    m_scale = new ScaleLabel(m_view->scaleText());
    m_scale->setObjectName(QStringLiteral("scaleLabel"));
    m_scale->setToolTip(QStringLiteral("Масштаб: цена деления шкалы времени (шаг подписанных делений)\n"
                                       "и ширина видимого окна. Меняется колесом мыши и кнопками масштаба."));
    m_scale->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);

    m_timeMode = new QComboBox;
    m_timeMode->setObjectName(QStringLiteral("timeMode"));
    m_timeMode->addItem(QStringLiteral("Время устройств"));
    m_timeMode->addItem(QStringLiteral("Время ПК"));
    m_timeMode->setToolTip(QStringLiteral("Время устройств: отсчёты стоят по времени из пакетов, точные интервалы.\n"
                                          "Время ПК: по моменту приёма, с задержками сети и пачками."));
    m_timeMode->setCurrentIndex(m_view->timeMode() == TimeMode::Device ? 0 : 1);

    m_axisMode = new QComboBox;
    m_axisMode->setObjectName(QStringLiteral("axisMode"));
    m_axisMode->addItem(QStringLiteral("От начала захвата"));
    m_axisMode->addItem(QStringLiteral("Реальное время"));
    m_axisMode->setToolTip(QStringLiteral("Подписи шкалы времени.\n"
                                          "От начала захвата: секунды от начала приёма.\n"
                                          "Реальное время: время суток по часам ПК."));
    m_axisMode->setCurrentIndex(m_view->wallClock() ? 1 : 0);

    /* Текст меняется на каждое движение мыши: его длина не должна раздвигать окно. */
    m_status = new QLabel;
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto *bar = new QHBoxLayout;

    bar->setContentsMargins(4, 2, 4, 2);
    bar->addWidget(m_follow);
    bar->addWidget(m_zoomIn);
    bar->addWidget(m_zoomOut);
    bar->addWidget(m_fit);
    bar->addWidget(m_clearCursors);
    bar->addWidget(m_group);
    bar->addSpacing(12);
    bar->addWidget(m_scale);
    bar->addSpacing(12);
    bar->addWidget(m_timeMode);
    bar->addWidget(m_axisMode);
    bar->addWidget(m_help);
    bar->addSpacing(12);
    bar->addWidget(m_status, 1);

    auto *layout = new QVBoxLayout(this);

    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addLayout(bar);
    layout->addWidget(m_view, 1);

    connect(m_follow, &QToolButton::toggled, m_view, &WaveformView::setFollow);
    connect(m_view, &WaveformView::followChanged, m_follow, &QToolButton::setChecked);
    connect(m_zoomIn, &QToolButton::clicked, m_view, [this] { m_view->zoomBy(0.5); });
    connect(m_zoomOut, &QToolButton::clicked, m_view, [this] { m_view->zoomBy(2.0); });
    connect(m_fit, &QToolButton::clicked, m_view, &WaveformView::fitAll);
    connect(m_clearCursors, &QToolButton::clicked, m_view, &WaveformView::clearCursors);
    connect(m_group, &QToolButton::toggled, m_view, &WaveformView::setGrouped);
    connect(m_help, &QToolButton::clicked, this, [this] {
        QWhatsThis::showText(m_help->mapToGlobal(QPoint(0, m_help->height())), WaveformView::helpText(), m_help);
    });
    connect(m_view, &WaveformView::statusChanged, m_status, &QLabel::setText);
    connect(m_view, &WaveformView::scaleChanged, m_scale, &QLabel::setText);

    connect(m_timeMode, QOverload<int>::of(&QComboBox::currentIndexChanged), m_view, [this](const int index) {
        m_view->setTimeMode(index == 0 ? TimeMode::Device : TimeMode::Pc);
    });

    connect(m_axisMode, QOverload<int>::of(&QComboBox::currentIndexChanged), m_view,
            [this](const int index) { m_view->setWallClock(index == 1); });
}

void PlotTab::updateIcons()
{
    /* Значки рисуются цветом палитры: при смене темы их нужно нарисовать заново. */
    const QPalette pal = palette();

    m_follow->setIcon(icon(Icon::Follow, pal));
    m_zoomIn->setIcon(icon(Icon::ZoomIn, pal));
    m_zoomOut->setIcon(icon(Icon::ZoomOut, pal));
    m_fit->setIcon(icon(Icon::Fit, pal));
    m_clearCursors->setIcon(icon(Icon::ClearCursors, pal));
    m_group->setIcon(icon(Icon::Group, pal));
}

void PlotTab::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::PaletteChange) {
        updateIcons();
    }

    QWidget::changeEvent(event);
}

PlotConfig PlotTab::config() const
{
    PlotConfig config;

    config.timeMode = m_view->timeMode();
    config.wallClock = m_view->wallClock();
    config.spanUs = m_view->viewSpan();
    config.traces = m_view->traceConfigs();
    config.groups = m_view->groupConfigs();
    config.nameWidth = m_view->nameWidthSetting();
    config.rowZoom = m_view->rowZoom();

    return config;
}

void PlotTab::applyConfig(const PlotConfig &config)
{
    /* Список и вид меняются вместе: сигнал списка при том же индексе не приходит. */
    m_timeMode->setCurrentIndex(config.timeMode == TimeMode::Device ? 0 : 1);
    m_view->setTimeMode(config.timeMode);
    m_axisMode->setCurrentIndex(config.wallClock ? 1 : 0);
    m_view->setWallClock(config.wallClock);
    m_view->setViewSpan(config.spanUs);
    m_view->setNameWidth(config.nameWidth);
    m_view->setRowZoom(config.rowZoom);
    m_view->setGroupConfigs(config.groups);
    m_view->setTraceConfigs(config.traces);
}

} // namespace um
