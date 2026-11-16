#pragma once

/* Вкладка графика: панель управления, диаграммы и строка с курсорами. */

#include "app/workspace.h"

#include <QWidget>

class QComboBox;
class QLabel;
class QToolButton;

namespace um {

class Registry;
class WaveformView;

class PlotTab : public QWidget
{
    Q_OBJECT

public:
    explicit PlotTab(Registry *registry, QWidget *parent = nullptr);

    WaveformView *view() const { return m_view; }

    /* Режим времени, подписи шкалы, ширина окна и лучи; имя вкладки знает главное окно, здесь оно пусто. */
    PlotConfig config() const;

    /* name игнорируется. */
    void applyConfig(const PlotConfig &config);

private:
    WaveformView *m_view;
    QToolButton *m_follow;
    QComboBox *m_timeMode;
    QComboBox *m_axisMode;
    QLabel *m_status;
};

} // namespace um
