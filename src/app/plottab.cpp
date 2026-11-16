#include "app/plottab.h"

#include "app/waveformview.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QToolButton>
#include <QVBoxLayout>

namespace um {

namespace {

QToolButton *makeButton(const QString &text, const QString &tip)
{
    auto *button = new QToolButton;

    button->setText(text);
    button->setToolTip(tip);
    button->setAutoRaise(true);

    return button;
}

} // namespace

PlotTab::PlotTab(Registry *registry, QWidget *parent) : QWidget(parent)
{
    m_view = new WaveformView(registry);

    m_follow = makeButton(QStringLiteral("Слежение"),
                          QStringLiteral("Держать правый край на текущем моменте. Сдвиг мышью выключает слежение;\n"
                                         "данные при этом продолжают приниматься."));
    m_follow->setObjectName(QStringLiteral("followButton"));
    m_follow->setCheckable(true);
    m_follow->setChecked(m_view->follow());

    auto *zoomIn = makeButton(QStringLiteral("Крупнее"), QStringLiteral("Приблизить (колесо мыши над графиком)"));
    auto *zoomOut = makeButton(QStringLiteral("Мельче"), QStringLiteral("Отдалить (колесо мыши над графиком)"));
    auto *fit = makeButton(QStringLiteral("Показать всё"), QStringLiteral("Вместить в окно всё принятое по лучам экрана"));
    auto *cursors = makeButton(QStringLiteral("Убрать курсоры"),
                               QStringLiteral("Курсоры X1 и X2 ставятся правой кнопкой мыши по очереди или кнопкой мыши по шкале\n"
                                              "времени (левая - X1, правая - X2); поставленный курсор можно перетащить."));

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
    bar->addWidget(zoomIn);
    bar->addWidget(zoomOut);
    bar->addWidget(fit);
    bar->addWidget(cursors);
    bar->addSpacing(12);
    bar->addWidget(m_timeMode);
    bar->addWidget(m_axisMode);
    bar->addSpacing(12);
    bar->addWidget(m_status, 1);

    auto *layout = new QVBoxLayout(this);

    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addLayout(bar);
    layout->addWidget(m_view, 1);

    connect(m_follow, &QToolButton::toggled, m_view, &WaveformView::setFollow);
    connect(m_view, &WaveformView::followChanged, m_follow, &QToolButton::setChecked);
    connect(zoomIn, &QToolButton::clicked, m_view, [this] { m_view->zoomBy(0.5); });
    connect(zoomOut, &QToolButton::clicked, m_view, [this] { m_view->zoomBy(2.0); });
    connect(fit, &QToolButton::clicked, m_view, &WaveformView::fitAll);
    connect(cursors, &QToolButton::clicked, m_view, &WaveformView::clearCursors);
    connect(m_view, &WaveformView::statusChanged, m_status, &QLabel::setText);

    connect(m_timeMode, QOverload<int>::of(&QComboBox::currentIndexChanged), m_view, [this](const int index) {
        m_view->setTimeMode(index == 0 ? TimeMode::Device : TimeMode::Pc);
    });

    connect(m_axisMode, QOverload<int>::of(&QComboBox::currentIndexChanged), m_view,
            [this](const int index) { m_view->setWallClock(index == 1); });
}

PlotConfig PlotTab::config() const
{
    PlotConfig config;

    config.timeMode = m_view->timeMode();
    config.wallClock = m_view->wallClock();
    config.spanUs = m_view->viewSpan();
    config.traces = m_view->traceConfigs();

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
    m_view->setTraceConfigs(config.traces);
}

} // namespace um
