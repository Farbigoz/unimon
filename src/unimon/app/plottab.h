#pragma once

/*
 * Вкладка графика: панель управления, диаграммы и строка с курсорами.
 *
 * На панели: кнопки-значки (слежение, крупнее, мельче, показать всё, убрать
 * курсоры, группировка лучей по устройству - groupButton) с названием действия в
 * подсказке, надпись масштаба (цена деления и ширина окна, scaleLabel), списки
 * режима времени и подписей шкалы, кнопка справки по управлению ("?", helpButton:
 * подсказка при наведении, по щелчку - тот же текст, пока не щёлкнут ещё раз), статус.
 */

#include "unimon/app/workspace.h"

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

protected:
    void changeEvent(QEvent *event) override;

private:
    void updateIcons();

    WaveformView *m_view;
    QToolButton *m_follow;
    QToolButton *m_zoomIn;
    QToolButton *m_zoomOut;
    QToolButton *m_fit;
    QToolButton *m_clearCursors;
    QToolButton *m_group;
    QToolButton *m_help;
    QLabel *m_scale;
    QComboBox *m_timeMode;
    QComboBox *m_axisMode;
    QLabel *m_status;
};

} // namespace um
