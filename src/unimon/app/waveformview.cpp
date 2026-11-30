/*
 * WaveformView: построение, состояние и его изменение снаружи - лучи, группы, окно по
 * времени, курсоры, метки; кадры таймера и слежение, полосы прокрутки, строка статуса.
 * Рисование - waveformpaint.cpp, мышь и клавиатура - waveforminput.cpp, меню и
 * диалоги - waveformmenus.cpp, значения и измерения - waveformmeasure.cpp.
 */

#include "unimon/app/waveformview_p.h"

#include "unimon/core/timeformat.h"

#include <QEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>

#include <cmath>

namespace um {

using namespace waveform;

namespace {

/* Пустая строка для периодов, у которых частота уже ничего не говорит. */
QString formatFrequency(const TimeUs period)
{
    const double hz = 1e6 / static_cast<double>(period);

    if (hz < 0.001) {
        return QString();
    }

    if (hz < 1.0) {
        return QStringLiteral("%1 мГц").arg(hz * 1e3, 0, 'g', 3);
    }

    if (hz >= 1e6) {
        return QStringLiteral("%1 МГц").arg(hz / 1e6, 0, 'g', 3);
    }

    if (hz >= 1e3) {
        return QStringLiteral("%1 кГц").arg(hz / 1e3, 0, 'g', 3);
    }

    return QStringLiteral("%1 Гц").arg(hz, 0, 'g', 3);
}

} // namespace

QString WaveformView::signalMimeType()
{
    return QStringLiteral("application/x-unimon-signals");
}

WaveformView::WaveformView(Registry *registry, QWidget *parent)
    : QWidget(parent), m_registry(registry), m_layout(registry)
{
    setMouseTracking(true);
    setAcceptDrops(true);
    setFocusPolicy(Qt::StrongFocus);

    m_ownMarks = new MarkStore(this);
    m_marks = m_ownMarks;
    connect(m_marks, &MarkStore::changed, this, [this] { update(); });

    m_scroll = new QScrollBar(Qt::Vertical, this);
    applyRowHeights();
    connect(m_scroll, &QScrollBar::valueChanged, this, [this] { update(); });

    m_hscroll = new QScrollBar(Qt::Horizontal, this);
    m_hscroll->setObjectName(QStringLiteral("timeScroll"));
    m_hscrollHeight = m_hscroll->sizeHint().height();
    connect(m_hscroll, &QScrollBar::valueChanged, this, &WaveformView::onHScroll);
    connect(m_hscroll, &QScrollBar::actionTriggered, this, &WaveformView::onHScrollAction);
    connect(m_hscroll, &QScrollBar::sliderReleased, this, [this] { updateHScroll(); });

    setMinimumSize(uiPx(kDefaultNameWidth + 200), kRuler() + 3 * kLabelHeight() + m_hscrollHeight);

    connect(registry, &Registry::signalAdded, this, &WaveformView::resolve);
    connect(registry, &Registry::aboutToReset, this, &WaveformView::onAboutToReset);

    /* Данные приходят сами по себе, реестр о каждом отсчёте не сообщает: перерисовываемся по таймеру. */
    auto *timer = new QTimer(this);

    timer->setTimerType(Qt::PreciseTimer);
    connect(timer, &QTimer::timeout, this, &WaveformView::tick);
    timer->start(kFrameMs);

    m_autoScroll = new QTimer(this);
    m_autoScroll->setInterval(kAutoScrollMs);
    connect(m_autoScroll, &QTimer::timeout, this, &WaveformView::autoScrollRows);

    followTo(m_registry->now());
    updateScrollBar();
    updateHScroll();
    m_scale = scaleText();
}

void WaveformView::followTo(const TimeUs now)
{
    /*
     * Пока часы идут, начало окна кратно длительности пикселя: от кадра к кадру
     * картинка сдвигается на целое число пикселей, и все края сдвигаются одинаково.
     */
    m_axis.followTo(now, plotRect().width(), m_registry->clockRunning());
}

void WaveformView::onAboutToReset()
{
    /* Номера сигналов после сброса раздаются заново: луч ждёт сигнал и находит его по пути. */
    m_layout.unresolveAll();
    m_spanCache.clear();
    m_runs.clear();

    /* Метки, как и курсоры, отмечают места прежнего захвата. Общее хранилище стирает его владелец. */
    if (m_marks == m_ownMarks) {
        m_ownMarks->clear();
    }

    clearCursors();
    setFollow(true);
    followTo(m_registry->now());
    updateHScroll();
    updateStatus();
    update();
}

void WaveformView::tick()
{
    if (!isVisible()) {
        return;
    }

    const TimeUs now = m_registry->now();
    const quint64 revision = m_registry->revision();
    const bool changed = (revision != m_seenRevision);

    if (changed) {
        m_seenRevision = revision;
        m_lastChange = now;
    }

    /* Часы стоят: ничего не движется, перерисовка нужна только после изменения данных. */
    if (!m_registry->clockRunning() && !changed) {
        return;
    }

    if (m_follow) {
        /* Окно едет под неподвижным указателем: время под ним и значения рядом с именами меняются. */
        followTo(now);

        if (m_hover) {
            m_hoverTime = xToTime(m_hoverX);
            updateStatus();
        }

        update();
    } else if (now - m_lastChange < kHoldUs + 1000000) {
        /*
         * Окно стоит, но данные идут. Запас после последнего изменения нужен,
         * чтобы дорисовать, как замолчавшее устройство перестаёт считаться живым.
         * Плавность тут не нужна: картинка не едет, новые данные лишь дописываются.
         * При стоящих часах сюда попадает только кадр с изменением, его не пропускаем.
         */
        if (!m_registry->clockRunning() || ++m_idleFrames >= kIdleFrameDivider) {
            m_idleFrames = 0;
            update();
        }
    }

    /* После followTo: диапазон полосы растёт вместе с захватом, и окно к этому моменту уже на месте. */
    updateHScroll();
}

bool WaveformView::rowVisible(const int row) const
{
    if (!m_layout.rowShown(row)) {
        return false;
    }

    const int top = rowTop(row);

    return top + m_layout.rowHeight(m_layout.trace(row)) > kRuler() && top <= plotRect().bottom();
}

int WaveformView::nameWidth() const
{
    return qMax(kMinNameWidth(), qMin(uiPx(m_nameWidth), width() - m_scroll->width() - kMinPlotWidth()));
}

void WaveformView::setNameWidth(const int width)
{
    const int bounded = qBound(120, width, 4000);

    if (bounded == m_nameWidth) {
        return;
    }

    /* Левый край окна по времени остаётся на месте: меняется только то, сколько времени помещается. */
    m_nameWidth = bounded;
    updateScrollBar();
    updateHScroll();
    updateScale();
    update();
}

QVector<int> WaveformView::selectedTraces() const
{
    return m_layout.selectedTraces();
}

void WaveformView::removeSelected()
{
    const QVector<int> rows = m_layout.selectedTraces();

    for (int i = rows.size() - 1; i >= 0; i--) {
        removeTrace(rows[i]);
    }

    m_layout.selectOnly(m_layout.selected());
    update();
}

void WaveformView::addSignals(const QStringList &paths, const int row)
{
    if (!m_layout.add(paths, row)) {
        return;
    }

    /* Номера строк сдвинулись: взятый за имя луч уже не тот. */
    cancelRowDrag();
    updateScrollBar();
    update();
    emit tracesChanged();
}

void WaveformView::removeTrace(const int row)
{
    if (row < 0 || row >= m_layout.count()) {
        return;
    }

    cancelRowDrag();
    m_layout.remove(row);
    updateScrollBar();
    update();
    emit tracesChanged();
}

void WaveformView::removeSignal(const QString &path)
{
    const int row = m_layout.indexOf(path);

    if (row >= 0) {
        removeTrace(row);
    }
}

void WaveformView::clearTraces()
{
    if (m_layout.count() == 0) {
        return;
    }

    cancelRowDrag();
    m_layout.clear();
    updateScrollBar();
    update();
    emit tracesChanged();
}

QStringList WaveformView::tracePaths() const
{
    return m_layout.paths();
}

QVector<TraceConfig> WaveformView::traceConfigs() const
{
    return m_layout.configs();
}

void WaveformView::setTraceConfigs(const QVector<TraceConfig> &configs)
{
    const bool hadTraces = m_layout.count() > 0;

    cancelRowDrag();
    m_layout.setConfigs(configs);
    updateScrollBar();
    update();

    if (hadTraces || m_layout.count() > 0) {
        emit tracesChanged();
    }
}

void WaveformView::setTraceStyle(const int row, const TraceStyle style)
{
    if (!m_layout.setStyle(row, style)) {
        return;
    }

    updateScrollBar();
    update();
    emit tracesChanged();
}

QString WaveformView::traceDisplayName(const int row) const
{
    return (row < 0 || row >= m_layout.count()) ? QString() : m_layout.displayName(m_layout.trace(row));
}

void WaveformView::setTimeMode(const TimeMode mode)
{
    if (m_mode == mode) {
        return;
    }

    /* Обе шкалы лежат на одной оси и у текущего момента расходятся на миллисекунды: окно и курсоры не трогаем. */
    m_mode = mode;
    update();
}

void WaveformView::setWallClock(const bool on)
{
    if (m_wallClock == on) {
        return;
    }

    m_wallClock = on;
    updateStatus();
    updateScale();
    update();
}

void WaveformView::setFollow(const bool on)
{
    if (m_follow == on) {
        return;
    }

    m_follow = on;

    if (on) {
        followTo(m_registry->now());
    }

    updateHScroll();
    update();
    emit followChanged(on);
}

void WaveformView::setView(const TimeUs start, const TimeUs span)
{
    setFollow(false);
    m_axis.setStart(start);
    m_axis.setSpan(span);
    updateHScroll();
    updateScale();
    update();
}

void WaveformView::setViewSpan(const TimeUs span)
{
    m_axis.setSpan(span);

    if (m_follow) {
        followTo(m_registry->now());
    }

    updateHScroll();
    updateScale();
    update();
}

void WaveformView::zoomBy(const double factor)
{
    zoomAround(m_axis.middle(), factor);
}

void WaveformView::zoomAround(const TimeUs anchor, const double factor)
{
    m_axis.zoomAround(anchor, factor);

    /* При слежении правый край стоит на текущем моменте, меняется только глубина. */
    if (m_follow) {
        followTo(m_registry->now());
    }

    updateHScroll();
    updateScale();
    update();
}

void WaveformView::fitAll()
{
    const TimeUs now = m_registry->now();
    TimeUs first = now;
    bool any = false;

    /* Архив по участкам: весь период (в реестре очертание, а не данные). */
    if (archiveActive()) {
        const TimeUs span = qMax(TimeAxis::kMinSpan, now);

        setView(-span / 50, span + span / 25);
        return;
    }

    for (const Trace &trace : m_layout.traces()) {
        if (trace.signal < 0) {
            continue;
        }

        const SignalInfo &s = m_registry->signal(trace.signal);

        if (s.series.isEmpty()) {
            continue;
        }

        const TraceReader reader(s.series, m_registry->device(m_registry->group(s.group).device).clock, m_mode);

        first = qMin(first, reader.timeAt(0));
        any = true;
    }

    if (!any) {
        /* Лучам показать нечего: показываем весь захват от нуля, если он уже идёт. */
        if (now <= 0) {
            return;
        }

        first = 0;
    }

    const TimeUs span = qMax(TimeAxis::kMinSpan, now - first);

    setView(first - span / 50, span + span / 25);
}

void WaveformView::clearCursors()
{
    m_cursorSet[0] = m_cursorSet[1] = false;
    m_nextCursor = 0;
    m_dragCursor = -1;
    m_dragCursorButton = Qt::NoButton;
    setResizeCursor(false);
    updateStatus();
    update();
}

bool WaveformView::cursor(const int index, TimeUs *time) const
{
    if (index < 0 || index > 1 || !m_cursorSet[index]) {
        return false;
    }

    if (time) {
        *time = m_cursor[index];
    }

    return true;
}

void WaveformView::placeCursorAt(const int index, const TimeUs time)
{
    if (index < 0 || index > 1) {
        return;
    }

    m_cursor[index] = time;
    m_cursorSet[index] = true;
    m_nextCursor = index ^ 1;
    updateStatus();
    update();
}

QRect WaveformView::plotRect() const
{
    return QRect(nameWidth(), kRuler(), qMax(1, width() - nameWidth() - m_scroll->width()),
                 qMax(1, height() - kRuler() - m_hscrollHeight));
}

double WaveformView::timeToX(const TimeUs t) const
{
    return m_axis.timeToX(t, plotRect());
}

TimeUs WaveformView::xToTime(const int x) const
{
    return m_axis.xToTime(x, plotRect());
}

TimeUs WaveformView::usPerPixel() const
{
    return m_axis.usPerPixel(plotRect().width());
}

void WaveformView::groupsChanged()
{
    cancelRowDrag();
    updateScrollBar();
    updateStatus();
    update();
    emit tracesChanged();
}

bool WaveformView::addGroup(const QString &name)
{
    if (!m_layout.addGroup(name)) {
        return false;
    }

    groupsChanged();

    return true;
}

bool WaveformView::renameGroup(const QString &from, const QString &to)
{
    bool changed = false;

    if (!m_layout.renameGroup(from, to, &changed)) {
        return false;
    }

    if (changed) {
        groupsChanged();
    }

    return true;
}

void WaveformView::removeGroup(const QString &name, const bool withTraces)
{
    if (m_layout.removeGroup(name, withTraces)) {
        groupsChanged();
    }
}

void WaveformView::moveGroup(const QString &name, const int index)
{
    if (m_layout.moveGroup(name, index)) {
        groupsChanged();
    }
}

QString WaveformView::traceGroup(const int row) const
{
    return m_layout.traceGroup(row);
}

void WaveformView::setTraceGroup(const int row, const QString &group)
{
    const QString trimmed = group.trimmed();

    if (row < 0 || row >= m_layout.count() || m_layout.trace(row).group == trimmed) {
        return;
    }

    setGroupOfPaths({m_layout.trace(row).path}, trimmed);
}

void WaveformView::setGroupOfPaths(const QStringList &paths, const QString &group)
{
    m_layout.setGroupOfPaths(paths, group);
    groupsChanged();
}

QVector<GroupConfig> WaveformView::groupConfigs() const
{
    return m_layout.groupConfigs();
}

void WaveformView::setGroupConfigs(const QVector<GroupConfig> &groups)
{
    m_layout.setGroupConfigs(groups);
    groupsChanged();
}

void WaveformView::setGrouped(const bool on)
{
    if (m_layout.grouped() == on) {
        return;
    }

    /* Строки встают по-другому: взятый за имя луч отпускаем, имена укорачиваем заново. */
    cancelRowDrag();
    m_layout.setGrouped(on);
    updateScrollBar();
    update();
}

void WaveformView::setGroupCollapsed(const QString &group, const bool collapsed)
{
    if (m_layout.groupCollapsed(group) == collapsed) {
        return;
    }

    cancelRowDrag();
    m_layout.setGroupCollapsed(group, collapsed);
    updateScrollBar();
    update();
}

void WaveformView::setRowZoom(const double zoom)
{
    const double bounded = std::isfinite(zoom) ? qBound(1.0, zoom, kMaxRowZoom) : 1.0;

    if (bounded == m_rowZoom) {
        return;
    }

    m_rowZoom = bounded;
    cancelRowDrag();
    applyRowHeights();
    updateScrollBar();
    update();
}

void WaveformView::applyRowHeights()
{
    const double scale = uiScale() * m_rowZoom;
    const auto height = [scale](const int base) { return static_cast<int>(std::lround(base * scale)); };

    m_layout.setRowHeights(height(TraceLayout::kRowHeight), height(TraceLayout::kAnalogRowHeight),
                           uiPx(TraceLayout::kHeaderHeight));
    m_scroll->setSingleStep(kLabelHeight());
}

void WaveformView::zoomRowsAround(const int y, const double factor)
{
    /* Точка списка под указателем остаётся под ним: прокрутка растёт вместе со списком. */
    const int offset = qMax(0, y - kRuler());
    const int oldHeight = m_layout.contentHeight();
    const double anchor = m_scroll->value() + offset;

    setRowZoom(m_rowZoom * factor);

    const int newHeight = m_layout.contentHeight();

    if (oldHeight > 0 && newHeight != oldHeight) {
        m_scroll->setValue(static_cast<int>(std::lround(anchor * newHeight / oldHeight)) - offset);
    }
}

int WaveformView::rowTop(const int row) const
{
    const int content = m_layout.contentTop(row);

    /* Луч свёрнутой группы на экране не стоит: считаем его ниже всего списка, где он не виден. */
    const int top = (content >= 0) ? content : m_layout.contentHeight() + height();

    return kRuler() - m_scroll->value() + top;
}

int WaveformView::rowAt(const int y) const
{
    return (y < kRuler()) ? -1 : m_layout.traceAt(y - kRuler() + m_scroll->value());
}

int WaveformView::headerAt(const int y) const
{
    return (y < kRuler()) ? -1 : m_layout.headerAt(y - kRuler() + m_scroll->value());
}

QRect WaveformView::traceRect(const int row) const
{
    if (!m_layout.rowShown(row)) {
        return QRect();
    }

    return QRect(0, rowTop(row), width(), m_layout.rowHeight(m_layout.trace(row)));
}

QRect WaveformView::groupHeaderRect(const QString &group) const
{
    const int index = m_layout.headerItem(group);

    if (index < 0) {
        return QRect();
    }

    const RowItem &item = m_layout.rowItems()[index];

    return QRect(0, kRuler() - m_scroll->value() + item.top, width(), item.height);
}

void WaveformView::updateScrollBar()
{
    const int page = qMax(1, height() - kRuler() - m_hscrollHeight);
    const int w = m_scroll->sizeHint().width();

    m_scroll->setGeometry(width() - w, kRuler(), w, page);
    m_scroll->setPageStep(page);
    m_scroll->setRange(0, qMax(0, m_layout.contentHeight() - page));

    /* Полоса по времени стоит под графиком и вертикальную не задевает. */
    m_hscroll->setGeometry(nameWidth(), qMax(0, height() - m_hscrollHeight), qMax(1, width() - nameWidth() - w),
                           m_hscrollHeight);
}

void WaveformView::updateHScroll()
{
    /* Пока ползунок в руке, он не должен прыгать: диапазон обновится при отпускании. */
    if (m_hscrollBusy || m_hscroll->isSliderDown()) {
        return;
    }

    /*
     * При слежении "сейчас" - это правый край окна: отдельный вызов now() ушёл бы
     * вперёд и не дал бы ползунку дойти до края. Окно, вылезшее за [0, "сейчас"],
     * расширяет диапазон: ползунок не должен врать.
     */
    const TimeUs span = m_axis.span();
    const TimeUs now = m_follow ? m_axis.end() : m_registry->now();
    const TimeUs lo = qMin<TimeUs>(0, m_axis.start());
    const TimeUs hi = qMax(now, m_axis.end());
    const TimeUs total = hi - lo;
    int page = kScrollUnits;
    int maximum = 0;
    int value = 0;

    if (total > span) {
        page = qBound(1, static_cast<int>(std::llround(static_cast<double>(kScrollUnits) * static_cast<double>(span)
                                                       / static_cast<double>(total))),
                      kScrollUnits - 1);
        maximum = kScrollUnits - page;
        value = qBound(0, static_cast<int>(std::llround(static_cast<double>(m_axis.start() - lo) * maximum
                                                        / static_cast<double>(total - span))),
                       maximum);
    }

    m_hscrollLo = lo;
    m_hscrollHi = hi;
    m_hscrollMax = maximum;

    /* Каждый кадр при слежении диапазон почти не меняется: без изменений полосу не трогаем. */
    if (m_hscroll->maximum() == maximum && m_hscroll->pageStep() == page && m_hscroll->value() == value) {
        return;
    }

    /* Сигналы заблокированы: программное движение ползунка не должно сдвигать окно обратно. */
    const QSignalBlocker blocker(m_hscroll);

    m_hscroll->setRange(0, maximum);
    m_hscroll->setPageStep(page);
    m_hscroll->setSingleStep(qMax(1, page / 10));
    m_hscroll->setValue(value);
}

void WaveformView::onHScrollAction(const int action)
{
    const TimeUs span = m_axis.span();
    TimeUs delta = 0;
    int sign = 1;

    switch (action) {
    case QAbstractSlider::SliderSingleStepAdd:
        delta = span / 10;
        break;
    case QAbstractSlider::SliderSingleStepSub:
        delta = span / 10;
        sign = -1;
        break;
    case QAbstractSlider::SliderPageStepAdd:
        delta = span * 9 / 10;
        break;
    case QAbstractSlider::SliderPageStepSub:
        delta = span * 9 / 10;
        sign = -1;
        break;
    default:
        /* Перетаскивание и переход в начало или конец - по абсолютному положению, см. onHScroll(). */
        m_hscrollAction = false;
        return;
    }

    /*
     * Условная единица полосы на длинном захвате больше окна, поэтому шаг считаем
     * по окну. Следом Qt сам сдвинет значение на свою единицу: этот сигнал глотаем
     * и ставим полосу по окну уже из цикла событий.
     */
    m_hscrollAction = true;
    QTimer::singleShot(0, this, [this] {
        m_hscrollAction = false;
        updateHScroll();
    });

    const TimeUs last = m_hscrollHi - span;

    if (last < m_hscrollLo) {
        return;
    }

    m_hscrollBusy = true;
    setFollow(false);
    m_hscrollBusy = false;

    m_axis.setStart(qBound(m_hscrollLo, m_axis.start() + sign * delta, last));

    if (m_hover) {
        m_hoverTime = xToTime(m_hoverX);
        updateStatus();
    }

    update();
}

void WaveformView::onHScroll(const int value)
{
    if (m_hscrollAction || m_hscrollMax <= 0) {
        return;
    }

    /* Оба края берутся точно, без округления. */
    const TimeUs span = m_axis.span();
    const TimeUs start = (value >= m_hscrollMax)
                             ? m_hscrollHi - span
                             : m_hscrollLo
                                   + static_cast<TimeUs>(std::llround(static_cast<double>(value)
                                                                      * static_cast<double>(m_hscrollHi - m_hscrollLo - span)
                                                                      / m_hscrollMax));

    /* Выключаясь, слежение пересчитало бы полосу и подвинуло ползунок из-под руки. */
    m_hscrollBusy = true;
    setFollow(false);
    m_hscrollBusy = false;

    m_axis.setStart(start);

    if (m_hover) {
        m_hoverTime = xToTime(m_hoverX);
        updateStatus();
    }

    update();
}

void WaveformView::resolve(const int signalId)
{
    if (!m_layout.resolve(m_registry->signal(signalId).path, signalId)) {
        return;
    }

    /* Вид сигнала стал известен: высота строки могла смениться. */
    updateScrollBar();
    updateStatus();
    update();
}

LabelClock WaveformView::labelClock() const
{
    LabelClock clock;

    clock.wall = m_wallClock;
    clock.originWallMs = m_registry->originWallMs();

    return clock;
}

RulerScale WaveformView::rulerScale() const
{
    return m_axis.rulerScale(plotRect().width(), labelClock(), font());
}

QVector<TimeUs> WaveformView::majorTicks() const
{
    return m_axis.majorTicks(rulerScale());
}

QStringList WaveformView::majorTickLabels() const
{
    return m_axis.majorTickLabels(rulerScale(), labelClock());
}

QString WaveformView::scaleText() const
{
    return m_axis.scaleText(rulerScale());
}

void WaveformView::updateScale()
{
    const QString text = scaleText();

    if (text != m_scale) {
        m_scale = text;
        emit scaleChanged(text);
    }
}

QString WaveformView::statusTime(const TimeUs t, const TimeUs step) const
{
    return m_axis.statusTime(t, step, labelClock(), m_registry->now());
}

void WaveformView::updateStatus()
{
    /* Точность записи - по масштабу: миллисекунды, пока пиксель не мельче миллисекунды. */
    const TimeUs step = usPerPixel() >= 1000 ? 1000 : 1;
    QStringList parts;

    if (m_hover) {
        parts.append(QStringLiteral("t = %1").arg(statusTime(m_hoverTime, step)));
    }

    for (int i = 0; i < 2; i++) {
        if (m_cursorSet[i]) {
            parts.append(QStringLiteral("X%1 = %2").arg(i + 1).arg(statusTime(m_cursor[i], step)));
        }
    }

    if (m_cursorSet[0] && m_cursorSet[1]) {
        const TimeUs delta = qAbs(m_cursor[1] - m_cursor[0]);
        QString text = QStringLiteral("ΔT = %1").arg(formatDuration(delta));

        const QString frequency = (delta > 0) ? formatFrequency(delta) : QString();

        if (!frequency.isEmpty()) {
            text += QStringLiteral(" (%1)").arg(frequency);
        }

        parts.append(text);

        /* Измерение выбранного луча целиком: в колонке имён оно может не поместиться. */
        const int selected = m_layout.selected();

        if (selected >= 0 && selected < m_layout.count() && measure(m_layout.trace(selected))) {
            const Trace &trace = m_layout.trace(selected);

            parts.append(QStringLiteral("%1: %2, %3")
                             .arg(m_layout.displayName(trace), measureLine1(trace), measureLine2(trace)));
        }
    }

    if (!m_hint.isEmpty()) {
        parts.append(m_hint);
    }

    const QString status = parts.join(QStringLiteral("   ·   "));

    if (status != m_status) {
        m_status = status;
        emit statusChanged(status);
    }
}

void WaveformView::setHint(const QString &text)
{
    if (m_hint == text) {
        return;
    }

    m_hint = text;
    updateStatus();
}

void WaveformView::changeEvent(QEvent *event)
{
    /* Другой шрифт - другие укороченные имена и, в реальном времени, другая цена деления. */
    if (event->type() == QEvent::FontChange) {
        for (int row = 0; row < m_layout.count(); row++) {
            m_layout.trace(row).elidedWidth = -1;
        }

        updateScale();
        update();
    }

    QWidget::changeEvent(event);
}

void WaveformView::resizeEvent(QResizeEvent *)
{
    updateScrollBar();

    /* Шаг делений подбирается по ширине графика: у другой ширины может быть другая цена деления. */
    updateScale();
}

void WaveformView::setDarkTheme(const bool dark)
{
    if (m_dark == dark) {
        return;
    }

    m_dark = dark;
    update();
}

void WaveformView::setMarks(MarkStore *marks)
{
    MarkStore *next = marks ? marks : m_ownMarks;

    if (next == m_marks) {
        return;
    }

    disconnect(m_marks, nullptr, this, nullptr);
    m_marks = next;
    connect(m_marks, &MarkStore::changed, this, [this] { update(); });
    update();
}

int WaveformView::addPointMark(const TimeUs time, const QString &signal, const QString &text)
{
    Mark mark;

    mark.start = time;
    mark.end = time;
    mark.signal = signal;
    mark.text = text;

    return m_marks->add(mark);
}

int WaveformView::addIntervalMark(const QString &text)
{
    if (!m_cursorSet[0] || !m_cursorSet[1]) {
        return 0;
    }

    Mark mark;

    mark.interval = true;
    mark.start = qMin(m_cursor[0], m_cursor[1]);
    mark.end = qMax(m_cursor[0], m_cursor[1]);
    mark.text = text;

    /* Сигнал интервала - выбранный луч: обычно это тот, на котором интервал мерили. */
    if (m_layout.selected() >= 0 && m_layout.selected() < m_layout.count()) {
        mark.signal = m_layout.trace(m_layout.selected()).path;
    }

    return m_marks->add(mark);
}

} // namespace um
