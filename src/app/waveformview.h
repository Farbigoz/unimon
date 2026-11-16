#pragma once

/*
 * Временные диаграммы: набор лучей на общей оси времени.
 *
 * Луч привязан к сигналу по пути, а не к каналу или окну: на одном экране могут
 * стоять сигналы разных устройств. Сигнал, которого ещё нет в реестре, остаётся
 * на экране и оживает, когда появится. История хранится в реестре, поэтому луч
 * сразу показывает всё, что было принято до его добавления.
 *
 * Управление: колесо - масштаб, левая кнопка - сдвиг, правая - курсоры X1 и X2
 * по очереди (примагничиваются к сменам значений, Alt отключает), правая кнопка
 * по имени луча - меню луча, Delete - убрать выбранный луч. Левая кнопка по имени
 * луча выбирает его; если, не отпуская, потянуть по вертикали (дальше четырёх
 * пикселей), луч берётся и переставляется: место вставки показано линией, у
 * верхнего и нижнего края список прокручивается сам, отпускание ставит луч туда.
 * Esc, потеря фокуса и потерянное отпускание перестановку отменяют. Левая кнопка у линии
 * поставленного курсора (в пяти пикселях) берёт курсор и ведёт его за указателем,
 * окно при этом стоит; первое же движение выключает слежение, иначе курсор уехал
 * бы из-под указателя вместе с окном (одно нажатие слежение не трогает). По шкале
 * времени сверху (в пределах графика): левая кнопка ставит X1, правая - X2, и
 * курсор можно вести, не отпуская кнопку. Перетаскивание кончается и тогда, когда
 * отпускание досталось не виджету: движение без кнопки, потеря фокуса, меню луча.
 * Внизу полоса прокрутки по времени (весь захват от нуля до "сейчас"): ползунок
 * ставит окно по положению, стрелки и щелчки сдвигают его на 1/10 и 9/10 ширины;
 * любой сдвиг выключает слежение.
 *
 * Шкала подписывается либо временем от начала захвата, либо реальным временем
 * (время суток по часам ПК); в обоих случаях деления стоят на круглых значениях
 * того, что подписано. Деление на полночь в реальном времени подписано датой, а
 * в строке статуса дата пишется, когда окно или захват переходят через полночь.
 * Если начало захвата по часам ПК неизвестно, шкала рисуется как "от начала
 * захвата" с пометкой, хотя wallClock() остаётся включённым. Масштаб для надписи
 * над графиком (scaleText) - цена деления, то есть шаг подписанных делений, и
 * ширина окна; при каждом его изменении приходит scaleChanged. В виде "состояние"
 * у enum-сигналов цвет полосы зависит от значения, а не от луча: одно значение -
 * один цвет на всех лучах.
 *
 * Время берётся из реестра (Registry::now): ось отсчитывается от начала захвата.
 * При слежении окно не уходит левее нуля: захват начинается с окна [0, ширина],
 * и оно едет, только когда "сейчас" дошло до его правого края. Пока часы идут,
 * кадр рисуется примерно 60 раз в секунду, а начало окна при слежении кратно
 * длительности пикселя: картинка сдвигается на целые пиксели, все края вместе,
 * правый край окна отстаёт от "сейчас" меньше чем на пиксель. Пока часы реестра
 * стоят, экран перерисовывается лишь при изменении данных, и правый край стоит
 * ровно на остановке. При сбросе реестра лучи остаются и ждут сигналов с теми же
 * путями, курсоры снимаются.
 */

#include "app/traceconfig.h"
#include "core/registry.h"
#include "core/timeformat.h"
#include "core/trace.h"

#include <QColor>
#include <QHash>
#include <QLine>
#include <QRect>
#include <QStringList>
#include <QVector>
#include <QWidget>

class QScrollBar;
class QTimer;

namespace um {

/* Цвет полосы состояния по значению enum: 0 - приглушённый серый, остальные из палитры по кругу. */
QColor stateValueColor(qint64 value);

/*
 * Где пишется подпись полосы box в видимой части visible: от левого края видимого
 * (с отступом), а не от начала полосы, если оно ушло влево за край; справа - не
 * дальше края полосы и видимой части.
 */
QRect stateLabelRect(const QRect &box, const QRect &visible);

class WaveformView : public QWidget
{
    Q_OBJECT

public:
    /* Тип данных при перетаскивании сигналов: пути через перевод строки, UTF-8. */
    static QString signalMimeType();

    explicit WaveformView(Registry *registry, QWidget *parent = nullptr);

    /* Добавляет лучи перед строкой row (в конец при row < 0). Уже стоящие пути пропускаются. */
    void addSignals(const QStringList &paths, int row = -1);
    void removeTrace(int row);
    void clearTraces();

    /* Убирает луч с таким путём, если он есть. */
    void removeSignal(const QString &path);

    int traceCount() const { return m_traces.size(); }
    QStringList tracePaths() const;

    /* Лучи сверху вниз. */
    QVector<TraceConfig> traceConfigs() const;

    /*
     * Заменяет все лучи. Пустые и повторные пути пропускаются, color < 0 - свободный
     * номер цвета. Выбор луча сбрасывается.
     */
    void setTraceConfigs(const QVector<TraceConfig> &configs);

    /* false, пока сигнала с таким путём нет в реестре. */
    bool traceResolved(int row) const { return m_traces[row].signal >= 0; }

    /* Подпись значения луча рядом с именем: под указателем, иначе в X1, иначе на правом краю окна. */
    QString traceValueText(int row);

    /* Выбранный луч или -1. */
    int selectedTrace() const { return m_selected; }

    TraceStyle traceStyle(int row) const { return m_traces[row].style; }
    void setTraceStyle(int row, TraceStyle style);
    int traceColor(const int row) const { return m_traces[row].color; }

    TimeMode timeMode() const { return m_mode; }
    void setTimeMode(TimeMode mode);

    /* Подписи шкалы: false - время от начала захвата, true - реальное время (по часам ПК). */
    bool wallClock() const { return m_wallClock; }
    void setWallClock(bool on);

    /* Времена подписанных (крупных) делений шкалы в текущем окне на оси времени, по возрастанию. */
    QVector<TimeUs> majorTicks() const;

    /* Подписи тех же делений. */
    QStringList majorTickLabels() const;

    /*
     * Масштаб текстом: "100 мс/дел · окно 2 с". Цена деления - шаг majorTicks();
     * единицы подбираются (мкс, мс, с, мин, ч), до трёх значащих цифр.
     */
    QString scaleText() const;

    /* Слежение: правый край окна держится на текущем моменте. */
    bool follow() const { return m_follow; }
    void setFollow(bool on);

    TimeUs viewStart() const { return m_viewStart; }
    TimeUs viewSpan() const { return m_viewSpan; }
    void setView(TimeUs start, TimeUs span);

    /* Меняет ширину окна, не трогая слежение: без него начало окна остаётся на месте. */
    void setViewSpan(TimeUs span);

    /* factor < 1 приближает. Без слежения масштаб меняется вокруг середины окна. */
    void zoomBy(double factor);

    /* Показать всё принятое по лучам экрана; без данных - весь захват, если он не пуст. */
    void fitAll();

    void clearCursors();

    /* Стоит ли курсор X1 (index 0) или X2 (index 1); time получает его положение на оси. */
    bool cursor(int index, TimeUs *time = nullptr) const;

signals:
    void followChanged(bool on);
    void statusChanged(const QString &text);
    void tracesChanged();

    /* Изменился scaleText(): масштаб, ширина графика или вид подписей шкалы. */
    void scaleChanged(const QString &text);

protected:
    void paintEvent(QPaintEvent *event) override;
    void changeEvent(QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    struct Trace {
        QString path;
        int signal = -1; // номер в реестре или -1, пока сигнал не появился
        int color = 0;   // номер цвета: закреплён за лучом и не меняется при перестановках
        TraceStyle style = TraceStyle::Auto;

        /* Имя, укороченное под ширину elidedWidth: пересчитывается, только когда ширина изменилась. */
        QString elidedName;
        int elidedWidth = -1;
    };

    /* Разметка шкалы в "времени подписи" t + offset: offset = 0, кроме режима реального времени. */
    struct RulerScale {
        AxisTicks ticks;
        TimeUs offset = 0;
        bool valid = false;
    };

    void tick();
    void followTo(TimeUs now);
    void onAboutToReset();
    bool rowVisible(int row) const;

    QRect plotRect() const;
    double timeToX(TimeUs t) const;
    TimeUs xToTime(int x) const;
    TimeUs usPerPixel() const;

    int rowHeight(const Trace &trace) const;
    int rowTop(int row) const;
    int rowAt(int y) const;
    int contentHeight() const;
    void updateScrollBar();
    void updateHScroll();
    void onHScroll(int value);
    void onHScrollAction(int action);
    void cancelDrags();

    /* Перестановка лучей мышью за имя. */
    int insertionAt(int y) const;
    int insertionY(int index) const;
    void moveRowDrag(int y);
    void finishRowDrag();
    void cancelRowDrag();
    void autoScrollRows();
    void updateScale();

    bool wallActive() const;
    bool crossesMidnight() const;
    QString wallDate(TimeUs t) const;
    QString tickLabel(TimeUs u, TimeUs majorStep) const;

    TimeUs labelOffset() const;
    RulerScale rulerScale() const;
    QString statusTime(TimeUs t, TimeUs step) const;
    int cursorAt(const QPoint &pos) const;
    void setResizeCursor(bool on);
    void placeCursor(int index, int x, bool snap);

    TraceStyle effectiveStyle(const Trace &trace) const;
    QString valueLabel(const SignalInfo &s, const QVector<AxisSpan> &spans, const TraceReader &reader) const;
    const QVector<AxisSpan> &spansFor(int device, TimeUs now);
    TimeUs snapToEdge(TimeUs t) const;
    void zoomAround(TimeUs anchor, double factor);
    void showTraceMenu(int row, const QPoint &globalPos);
    void resolve(int signalId);
    void updateStatus();

    void drawRuler(QPainter &p, const QRect &plot);
    void drawRow(QPainter &p, int row, const QRect &plot, TimeUs now);
    void drawBit(QPainter &p, const QRect &r, const QColor &color);
    void drawState(QPainter &p, const QRect &r, const QColor &color, const SignalInfo &signal);
    void drawAnalog(QPainter &p, const QRect &r, const QColor &color, const SignalInfo &signal, QString &scaleText);
    void drawCursors(QPainter &p, const QRect &plot);

    Registry *m_registry;
    QVector<Trace> m_traces;
    QScrollBar *m_scroll;  // по строкам, справа
    QScrollBar *m_hscroll; // по времени, снизу
    int m_hscrollHeight = 0;

    TimeMode m_mode = TimeMode::Device;
    bool m_wallClock = false;
    bool m_follow = true;
    TimeUs m_viewStart = 0;
    TimeUs m_viewSpan = 10000000;

    bool m_cursorSet[2] = {false, false};
    TimeUs m_cursor[2] = {0, 0};
    int m_nextCursor = 0;
    int m_dragCursor = -1; // какой курсор ведут сейчас
    Qt::MouseButton m_dragCursorButton = Qt::NoButton;
    int m_cursorGrabX = 0; // где взяли курсор: движение отсюда выключает слежение

    /* Что показывает полоса по времени: границы диапазона и число её единиц. */
    TimeUs m_hscrollLo = 0;
    TimeUs m_hscrollHi = 0;
    int m_hscrollMax = 0;
    bool m_hscrollBusy = false;
    bool m_hscrollAction = false; // идёт шаг стрелкой или страницей: абсолютное положение Qt игнорируем

    bool m_hover = false;
    int m_hoverX = 0;
    TimeUs m_hoverTime = 0;
    int m_selected = -1;
    int m_nextColor = 0;

    quint64 m_seenRevision = 0;
    TimeUs m_lastChange = 0; // когда данные реестра менялись в последний раз

    bool m_dragging = false;
    bool m_dragMoved = false;
    int m_dragStartX = 0;
    TimeUs m_dragStartView = 0;

    /* Перестановка: какой луч держат (-1 - никакой), взят ли он уже и куда встанет. */
    int m_rowDrag = -1;
    bool m_rowDragActive = false;
    int m_rowDragPressY = 0;
    int m_rowDragY = 0;
    int m_rowDropIndex = -1; // место вставки: перед лучом с этим номером, traceCount() - в конец
    QTimer *m_autoScroll;

    int m_idleFrames = 0; // кадры таймера, пропущенные, пока окно стоит

    QString m_status;
    QString m_scale;

    /* Живут в пределах одного кадра; списки фигур не освобождаются, чтобы не выделять память на каждый луч. */
    QHash<int, QVector<AxisSpan>> m_spanCache;
    QVector<TraceRun> m_runs;
    QVector<QLine> m_lines;
    QVector<QRect> m_rects;
    QVector<QRect> m_plates;
};

} // namespace um
