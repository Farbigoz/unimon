#pragma once

/*
 * Временные диаграммы: набор лучей на общей оси времени.
 *
 * Луч привязан к сигналу по пути, а не к каналу или окну: на одном экране могут
 * стоять сигналы разных устройств. Сигнал, которого ещё нет в реестре, остаётся
 * на экране и оживает, когда появится. История хранится в реестре, поэтому луч
 * сразу показывает всё, что было принято до его добавления.
 *
 * Управление (полный список для пользователя - helpText()):
 *  - колесо - масштаб, левая кнопка - сдвиг, правая - курсоры X1 и X2 по очереди
 *    (примагничиваются к сменам значений, Alt отключает);
 *  - Shift + левая кнопка с протяжкой - выделение участка по времени, отпускание
 *    ставит на него окно (выделение уже нескольких пикселей не считается, Esc отменяет);
 *  - правая кнопка по имени луча - меню луча (вид, порядок, "Найти значение...",
 *    убрать), Delete - убрать выбранный луч;
 *  - стрелки влево и вправо ставят X1 на соседнюю смену значения выбранного луча
 *    (с Shift - X2), Ctrl со стрелками - переход к соседней закладке, B - закладка;
 *  - левая кнопка по имени луча выбирает его; если, не отпуская, потянуть по
 *    вертикали (дальше четырёх пикселей), луч берётся и переставляется: место
 *    вставки показано линией, у верхнего и нижнего края список прокручивается сам,
 *    отпускание ставит луч туда. Esc, потеря фокуса и потерянное отпускание
 *    перестановку отменяют;
 *  - левая кнопка у линии поставленного курсора (в пяти пикселях) берёт курсор и
 *    ведёт его за указателем, окно при этом стоит; первое же движение выключает
 *    слежение, иначе курсор уехал бы из-под указателя вместе с окном;
 *  - по шкале времени сверху (в пределах графика): левая кнопка ставит X1, правая -
 *    X2, и курсор можно вести, не отпуская кнопку; двойной щелчок ставит закладку,
 *    правая кнопка по флажку закладки - её меню.
 * Перетаскивание кончается и тогда, когда отпускание досталось не виджету:
 * движение без кнопки, потеря фокуса, меню луча. Внизу полоса прокрутки по
 * времени (весь захват от нуля до "сейчас"): ползунок ставит окно по положению,
 * стрелки и щелчки сдвигают его на 1/10 и 9/10 ширины; любой сдвиг выключает слежение.
 *
 * Когда стоят оба курсора, справа от имени луча вместо значения - измерение:
 * значения в X1 и X2, у чисел разность (X2 - X1), и сколько раз значение сменилось
 * между курсорами. Смены считаются по номерам отсчётов (в истории хранятся только
 * смены), поэтому повтор того же значения после разрыва приёма тоже считается.
 *
 * Лучи, группы и выбор хранит TraceLayout (там же правила группировки по устройствам,
 * setGrouped, и своих групп, addGroup и setTraceGroup), окно по времени и разметку
 * шкалы - TimeAxis; виджет рисует их и переводит в пиксели. Заголовок группы
 * сворачивает её щелчком. Перестановка мышью при группировке по устройствам не
 * выводит луч из его группы. При своих группах луч, брошенный на заголовок, уходит
 * в эту группу; брошенный на луч - встаёт рядом с ним и берёт его группу; брошенный
 * ниже всего списка - выходит из группы. У имени без устройства полный путь - в подсказке.
 *
 * Закладки - отметки на оси времени с подписью; относятся к захвату и, как курсоры,
 * снимаются при сбросе реестра.
 *
 * Тема (setDarkTheme): тёмная, как у логического анализатора (по умолчанию), или
 * светлая; у светлой свои цвета лучей и состояний, темнее, чтобы читались на белом.
 *
 * Подписи шкалы (от начала захвата или реальное время) - см. TimeAxis. Если начало
 * захвата по часам ПК неизвестно, шкала рисуется как "от начала захвата" с пометкой,
 * хотя wallClock() остаётся включённым. При каждом изменении scaleText() приходит
 * scaleChanged. В виде "состояние" у enum-сигналов цвет полосы зависит от значения,
 * а не от луча: одно значение - один цвет на всех лучах.
 *
 * Большой архив, открытый по участкам (setArchive, ArchiveView): реестр - очертание
 * архива (лучи, разрывы приёма и перезапуски за весь период), отсчёты - из архива.
 * На отдалении луч рисуется по сводке (огибающая мин-макс у кривой, полосы по
 * значению на конец интервала у состояний; участок по сводке чуть подкрашен, в
 * углу графика - "сводка по ..."), а когда окно сужается до ArchiveView::detailSpanUs(),
 * вокруг него в фоне грузится подробный участок, и в его пределах луч рисуется
 * точно, как у захвата в памяти ("загрузка участка…" в углу, пока он грузится).
 * Значения у имени, под указателем и в измерении - точные в участке; по сводке
 * значение без смен в интервале точное, со сменами - размах или "было → стало",
 * число смен между курсорами - примерное (по минутам индекса). Переход к смене
 * (стрелки) работает по всему архиву, поиск значения - в пределах участка.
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

#include "unimon/app/timeaxis.h"
#include "unimon/app/traceconfig.h"
#include "unimon/app/tracelayout.h"
#include "unimon/app/valuequery.h"
#include "unimon/core/registry.h"
#include "unimon/core/timeformat.h"
#include "unimon/core/marks.h"
#include "unimon/core/trace.h"

#include <QColor>
#include <QHash>
#include <QLine>
#include <QPointer>
#include <QRect>
#include <QStringList>
#include <QVector>
#include <QWidget>

class QDialog;
class QMenu;
class QPainter;
class QScrollBar;
class QTimer;

namespace um {

class ArchiveView;

/* Цвет полосы состояния по значению enum: 0 - приглушённый серый, остальные из палитры по кругу. */
QColor stateValueColor(qint64 value);

/* То же для темы графика: у светлой свой ряд цветов, темнее. stateValueColor(v) - тёмная тема. */
QColor stateValueColor(qint64 value, bool dark);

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

    int traceCount() const { return m_layout.count(); }
    QStringList tracePaths() const;

    /* Лучи сверху вниз. */
    QVector<TraceConfig> traceConfigs() const;

    /*
     * Заменяет все лучи. Пустые и повторные пути пропускаются, color < 0 - свободный
     * номер цвета. Выбор луча сбрасывается.
     */
    void setTraceConfigs(const QVector<TraceConfig> &configs);

    /* false, пока сигнала с таким путём нет в реестре. */
    bool traceResolved(int row) const { return m_layout.trace(row).signal >= 0; }

    /* Подпись значения луча рядом с именем: под указателем, иначе в X1, иначе на правом краю окна. */
    QString traceValueText(int row);

    /*
     * Текст плашки у указателя мыши: "имя поля: значение" луча, над которым стоит указатель.
     * Пусто, когда указатель не над лучом, у луча в этот момент нет значения или идёт перетаскивание.
     */
    QString hoverValueText();

    /* Выбранный луч или -1. Когда выбрано несколько - тот, по которому щёлкнули последним. */
    int selectedTrace() const { return m_layout.selected(); }

    /*
     * Все выбранные лучи по возрастанию номера (только те, что на экране, не в свёрнутой
     * группе). Ctrl + щелчок по имени добавляет луч к выбранным или убирает, Shift + щелчок
     * выбирает все лучи от выбранного до этого. Выбранные лучи переставляются мышью,
     * уходят в группу и убираются (Delete) вместе.
     */
    QVector<int> selectedTraces() const;

    /*
     * Ширина колонки имён. Заданная ширина (nameWidthSetting, setNameWidth) - в пикселях
     * при 96 dpi: на экране 175% та же настройка даёт колонку в 1,75 раза шире, под
     * крупный шрифт. На экране (nameWidth) колонка не шире, чем позволяет окно: графику
     * остаётся не меньше 150 пикселей при 96 dpi. Меняется мышью за границу между именами и графиком.
     */
    int nameWidth() const;
    int nameWidthSetting() const { return m_nameWidth; }
    void setNameWidth(int width);

    TraceStyle traceStyle(int row) const { return m_layout.trace(row).style; }
    void setTraceStyle(int row, TraceStyle style);
    int traceColor(const int row) const { return m_layout.trace(row).color; }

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

    TimeUs viewStart() const { return m_axis.start(); }
    TimeUs viewSpan() const { return m_axis.span(); }
    void setView(TimeUs start, TimeUs span);

    /* Меняет ширину окна, не трогая слежение: без него начало окна остаётся на месте. */
    void setViewSpan(TimeUs span);

    /* factor < 1 приближает. Без слежения масштаб меняется вокруг середины окна. */
    void zoomBy(double factor);

    /* Показать всё принятое по лучам экрана; без данных - весь захват, если он не пуст. */
    void fitAll();

    /*
     * Вертикальный масштаб: во сколько раз строки лучей выше обычных (1 - обычные,
     * не больше kMaxRowZoom). Заголовки групп и шкала не меняются. Ctrl + колесо,
     * Ctrl + "+" / Ctrl + "-", Ctrl + 0 - обычная высота.
     */
    static constexpr double kMaxRowZoom = 8.0;
    double rowZoom() const { return m_rowZoom; }
    void setRowZoom(double zoom);

    void clearCursors();

    /* Стоит ли курсор X1 (index 0) или X2 (index 1); time получает его положение на оси. */
    bool cursor(int index, TimeUs *time = nullptr) const;

    /* Ставит курсор X1 (index 0) или X2 (index 1) в момент time; окно не трогает. */
    void placeCursorAt(int index, TimeUs time);

    /*
     * Измерение по лучу между курсорами: "RUN → STOP · 3 смены", у чисел ещё
     * "Δ +2.5 В". Пустая строка, если стоит не оба курсора или сигнала ещё нет.
     */
    QString traceMeasureText(int row);

    /* Сколько раз значение луча сменилось между курсорами; -1, если стоит не оба курсора или сигнала нет. */
    int traceChangeCount(int row);

    /*
     * Курсор X1 (cursorIndex 0) или X2 (1) - на ближайшую смену значения выбранного
     * луча правее (forward) или левее текущего положения курсора, а если курсор не
     * стоит - середины окна. Смена вне окна - окно сдвигается к ней, слежение
     * выключается. false (и подсказка в статусе), если луч не выбран или смены нет.
     */
    bool stepToChange(bool forward, int cursorIndex = 0);

    /*
     * Поиск по значению луча row: X1 - на начало ближайшего отрезка, где условие
     * выполнено, правее (forward) или левее X1, а без X1 - от начала окна. Найденное
     * место показывается, как в stepToChange(). false и сообщение в статусе, если не найдено.
     */
    bool findValue(int row, const ValueQuery &query, bool forward);

    /* Группировка лучей по устройству. */
    bool grouped() const { return m_layout.grouped(); }
    void setGrouped(bool on);

    /*
     * Свои группы лучей, в порядке показа. Имя группы - непустая строка без пробелов
     * по краям, имена не повторяются. addGroup и renameGroup возвращают false, если
     * имя пустое или занято (renameGroup - и если группы from нет).
     */
    QStringList groups() const { return m_layout.groups(); }
    bool addGroup(const QString &name);
    bool renameGroup(const QString &from, const QString &to);

    /* Убирает группу; её лучи остаются на графике вне групп (withTraces - убираются вместе с ней). */
    void removeGroup(const QString &name, bool withTraces = false);

    /* Ставит группу на место index в списке групп. */
    void moveGroup(const QString &name, int index);

    /* Группа луча; пусто - луч вне групп. Группа, которой ещё нет, заводится в конце списка. */
    QString traceGroup(int row) const;
    void setTraceGroup(int row, const QString &group);

    /* Группы для рабочего пространства. setGroupConfigs заменяет список; лучи исчезнувших групп выходят из групп. */
    QVector<GroupConfig> groupConfigs() const;
    void setGroupConfigs(const QVector<GroupConfig> &groups);

    /* Свёрнута ли группа: своя - по имени, при группировке по устройствам - по устройству (первая часть пути). */
    bool groupCollapsed(const QString &group) const { return m_layout.groupCollapsed(group); }
    void setGroupCollapsed(const QString &group, bool collapsed);

    /* Строка заголовка группы на экране; пустой прямоугольник, если такого заголовка сейчас нет. */
    QRect groupHeaderRect(const QString &group) const;

    /* Строка луча на экране (во всю ширину); пустой прямоугольник, если луч в свёрнутой группе. */
    QRect traceRect(int row) const;

    /* Имя луча так, как оно написано в колонке имён (без устройства, см. описание выше). */
    QString traceDisplayName(int row) const;

    /*
     * Метки захвата (точки и интервалы), которые показывает график. По умолчанию у
     * графика своё хранилище; окно программы даёт всем графикам общее - метки
     * относятся к захвату, а не к вкладке. nullptr возвращает собственное.
     * Собственное хранилище стирается при сбросе реестра, общее ведёт его владелец.
     */
    MarkStore *marks() const { return m_marks; }
    void setMarks(MarkStore *marks);

    /* Метка-точка в момент time на сигнале signal (путь; можно пусто). Возвращает номер метки. */
    int addPointMark(TimeUs time, const QString &signal, const QString &text);

    /* Метка-интервал между курсорами X1 и X2; 0, если оба курсора не стоят. */
    int addIntervalMark(const QString &text);

    /* Показывает метку: окно встаёт так, чтобы она была видна (интервал - целиком), слежение выключается. */
    bool showMark(int id);

    /* То же и курсоры на метку: X1 и X2 на границы интервала, у точки - один X1. */
    bool measureMark(int id);

    /* Показывает отрезок времени целиком (с полями), а при from == to - момент серединой окна. */
    void showRange(TimeUs from, TimeUs to);

    /*
     * Меню правой кнопки по графику в точке pos: курсоры X1 и X2 сюда, метка-точка,
     * метка-интервал между курсорами, ссылка на момент, экспорт в CSV. Меню
     * принадлежит вызвавшему. Действия названы: plotMenuX1, plotMenuX2, plotMenuPoint,
     * plotMenuInterval, plotMenuCopy, plotMenuExport, plotMenuClearCursors.
     */
    QMenu *createPlotMenu(const QPoint &pos, bool snap);

    /*
     * Окно - серединой на ближайшую метку правее (forward) или левее середины
     * окна, слежение выключается. false, если такой метки нет. Скрытые метки пропускаются.
     */
    bool gotoMark(bool forward);

    /* Тема графика: true - тёмная (по умолчанию), false - светлая. */
    bool darkTheme() const { return m_dark; }
    void setDarkTheme(bool dark);

    /* Справка по управлению графиком для пользователя: все клавиши и действия мыши. */
    static QString helpText();

    /* Большой архив по участкам (см. описание выше); nullptr - графики рисуют реестр. Объект общий для графиков. */
    void setArchive(ArchiveView *archive);
    ArchiveView *archive() const;

    /*
     * Отрезки луча row в текущем окне - то, что рисуется: отсчёты реестра (у архива -
     * участка) или сводка архива. Пусто, если сигнала нет.
     */
    QVector<TraceRun> traceRuns(int row);

    /* Надпись в углу графика архива: "сводка по 1 мин", "загрузка участка…"; пусто - всё окно подробно или архива нет. */
    QString archiveBadgeText() const;

    /* Разрешение сводки архива в текущем окне (кратно минуте индекса); 0 - архива нет. */
    TimeUs archiveResolution() const;

signals:
    void followChanged(bool on);
    void statusChanged(const QString &text);
    void tracesChanged();

    /* Метку выбрали на графике (щелчок по флажку): список меток выделяет её у себя. */
    void markActivated(int id);

    /* Изменился scaleText(): масштаб, ширина графика или вид подписей шкалы. */
    void scaleChanged(const QString &text);

    /* Из меню графика попросили экспорт в CSV: диалог показывает окно программы. */
    void exportRequested();

protected:
    void paintEvent(QPaintEvent *event) override;
    void changeEvent(QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    bool event(QEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    using Trace = TraceLayout::Trace;
    using RowItem = TraceLayout::RowItem;

    /* Цвета темы, флажки меток и кадр архива: waveformview_p.h. */
    struct Colors;
    struct Flag;
    struct ArchiveFrame;

    /* waveformview.cpp: кадры, окно, строки на экране, полосы прокрутки, статус. */
    void tick();
    void followTo(TimeUs now);
    void onAboutToReset();
    void resolve(int signalId);
    void zoomAround(TimeUs anchor, double factor);
    void applyRowHeights();
    void zoomRowsAround(int y, double factor);
    void groupsChanged();
    void setGroupOfPaths(const QStringList &paths, const QString &group);
    void removeSelected();

    QRect plotRect() const;
    double timeToX(TimeUs t) const;
    TimeUs xToTime(int x) const;
    TimeUs usPerPixel() const;

    /* Верх строки луча на экране; луч в свёрнутой группе считается ниже всего списка. */
    int rowTop(int row) const;
    bool rowVisible(int row) const;
    int rowAt(int y) const;
    int headerAt(int y) const;
    void updateScrollBar();
    void updateHScroll();
    void onHScroll(int value);
    void onHScrollAction(int action);

    LabelClock labelClock() const;
    RulerScale rulerScale() const;
    QString statusTime(TimeUs t, TimeUs step) const;
    void updateScale();
    void updateStatus();
    void setHint(const QString &text);

    /* waveforminput.cpp: мышь и клавиатура. */
    bool nearNameBorder(const QPoint &pos) const;
    int cursorAt(const QPoint &pos) const;
    void setResizeCursor(bool on);
    void placeCursor(int index, int x, bool snap);
    void cancelDrags();
    void finishSelection(int x);

    /* Перестановка лучей мышью за имя: места вставки - среди строк TraceLayout::dragCandidates(). */
    int insertionAt(int y) const;
    int insertionY(int index) const;
    void moveRowDrag(int y);
    void finishRowDrag();
    void finishGroupDrop();
    void cancelRowDrag();
    void autoScrollRows();

    /* waveformmenus.cpp: меню и диалоги. */
    void showTraceMenu(int row, const QPoint &globalPos);
    void showGroupMenu(int group, const QPoint &globalPos);
    void showFindDialog(int row);
    void promptNewGroup(const QStringList &paths);
    void promptPointMark(TimeUs time);
    void promptPointMark(TimeUs time, const QString &signal);
    void promptIntervalMark();
    void showMarkMenu(int index, const QPoint &globalPos);

    /* waveformmeasure.cpp: значения, измерение, переходы. */
    QString valueLabel(const SignalInfo &s, const QVector<AxisSpan> &spans, const TraceReader &reader) const;
    const QVector<AxisSpan> &spansFor(int device, TimeUs now);
    TimeUs snapToEdge(TimeUs t) const;

    /* Измерение между курсорами по лучу (из кэша луча); false - стоит не оба курсора или сигнала нет. */
    bool measure(Trace &trace);
    QString measureLine1(const Trace &trace) const;
    QString measureLine2(const Trace &trace) const;

    /* Показать момент t: если он вне окна, окно встаёт на него серединой и слежение выключается. */
    void reveal(TimeUs t);

    /* waveformarchive.cpp: большой архив - сводка, подробный участок, значения. */
    bool archiveActive() const;
    ArchiveFrame archiveFrame() const;
    void collectTraceRuns(const Trace &trace, const QVector<AxisSpan> &spans, QVector<TraceRun> &out);
    bool windowSignal(const QString &path, const Registry **registry, int *signal) const;
    QString archiveValueText(const Trace &trace, TimeUs t, bool shortForm);
    QString archiveValueLabel(const Trace &trace);
    bool archiveMeasure(Trace &trace);
    TimeUs archiveSnap(TimeUs t) const;
    bool archiveFindValue(const Trace &trace, const ValueQuery &query, TimeUs from, bool forward, bool inclusive,
                          TimeUs *found);
    void drawArchiveTint(QPainter &p, const QRect &plot);
    void drawArchiveBadge(QPainter &p, const QRect &plot);

    /* waveformpaint.cpp: рисование. */
    const Colors &colors() const;
    QColor lineColor(const Trace &trace) const;
    QVector<Flag> markFlags() const;
    int flagAt(const QPoint &pos) const;
    void drawRuler(QPainter &p, const QRect &plot, const QVector<Flag> &flags);
    void drawHeader(QPainter &p, const RowItem &item, const QRect &plot);
    void drawRow(QPainter &p, int row, const QRect &plot, TimeUs now);
    void drawBit(QPainter &p, const QRect &r, const QColor &color);
    void drawState(QPainter &p, const QRect &r, const QColor &color, const SignalInfo &signal);
    void drawAnalog(QPainter &p, const QRect &r, const QColor &color, const SignalInfo &signal, QString &scaleText);
    void drawCursors(QPainter &p, const QRect &plot, const QVector<Flag> &flags);

    Registry *m_registry;
    TraceLayout m_layout;
    TimeAxis m_axis;
    QScrollBar *m_scroll;  // по строкам, справа
    QScrollBar *m_hscroll; // по времени, снизу
    int m_hscrollHeight = 0;

    TimeMode m_mode = TimeMode::Device;
    bool m_wallClock = false;
    bool m_follow = true;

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
    int m_hoverY = 0;
    TimeUs m_hoverTime = 0;
    bool m_collapseOnRelease = false; // щелчок по одному из нескольких выбранных: остальные снимутся при отпускании
    int m_nameWidth = 280;       // пиксели при 96 dpi
    double m_rowZoom = 1.0;
    bool m_resizeNames = false; // тянут границу колонки имён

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

    /* Куда встанет луч, когда показаны свои группы: на заголовок, рядом с лучом или вон из групп. */
    int m_dropHeader = -1;      // номер группы, на заголовок которой бросают
    int m_dropRef = -1;         // луч, рядом с которым встанет взятый
    bool m_dropAfter = false;   // после m_dropRef, а не перед ним
    bool m_dropUngroup = false; // ниже всего списка: луч выходит из группы
    int m_dropLineY = -1;       // где рисовать линию вставки
    QTimer *m_autoScroll;

    int m_idleFrames = 0; // кадры таймера, пропущенные, пока окно стоит

    /* Выделение участка по времени (Shift + левая кнопка): от m_selectFromX до m_selectToX. */
    bool m_selecting = false;
    int m_selectFromX = 0;
    int m_selectToX = 0;

    MarkStore *m_ownMarks;
    MarkStore *m_marks;
    QPointer<ArchiveView> m_archive;
    QPointer<QDialog> m_findDialog;

    /* Курсор X1 до нажатия по шкале: двойной щелчок ставит закладку и возвращает X1 на место. */
    bool m_rulerPressSet = false;
    TimeUs m_rulerPressCursor = 0;

    bool m_dark = true;

    QString m_hint; // подсказка в конце статуса: до следующего действия
    QString m_status;
    QString m_scale;

    /* Живут в пределах одного кадра; списки фигур не освобождаются, чтобы не выделять память на каждый луч. */
    QHash<int, QVector<AxisSpan>> m_spanCache;
    QVector<TraceRun> m_runs;
    QVector<TraceRun> m_detailRuns; // отрезки участка архива, к ним приставляется сводка
    QVector<QLine> m_lines;
    QVector<QRect> m_rects;
    QVector<QRect> m_plates;
};

} // namespace um
