#include "app/waveformview.h"

#include "core/timeformat.h"

#include <QDateTime>
#include <QDragEnterEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <limits>

namespace um {

namespace {

constexpr int kRuler = 28;
constexpr int kNameWidth = 280;
constexpr int kRowHeight = 28;
constexpr int kAnalogRowHeight = 72;
constexpr int kMinLabelPx = 110;
constexpr int kSnapPx = 6;
constexpr TimeUs kDayUs = TimeUs(24) * 3600 * 1000000;
constexpr int kGrabPx = 5;
constexpr int kLabelGapPx = 24; // зазор между подписями: засечка, отступ текста и воздух

/* Единиц у полосы прокрутки по времени: время в мкс в int не помещается, переводим через масштаб. */
constexpr int kScrollUnits = 1000000000;

/*
 * Кадр при слежении: около 60 в секунду, таймер точный. Грубый таймер Windows с
 * шагом 15.6 мс давал при 40 мс кадры через 31 и 47 мс, и окно ехало рывками
 * разной длины; при 25 кадрах в секунду и сами рывки были по 4 пикселя.
 */
constexpr int kFrameMs = 16;

/* Окно стоит, а данные идут: дорисовываем каждый третий кадр, 20 раз в секунду хватает. */
constexpr int kIdleFrameDivider = 3;

/* Перестановка лучей: с какого сдвига по вертикали луч считается взятым, и автопрокрутка у краёв. */
constexpr int kRowDragPx = 4;
constexpr int kAutoScrollMs = 30;
constexpr int kAutoScrollZone = 20;
const QColor kDropLine(0xff, 0xff, 0xff);

constexpr TimeUs kMinSpan = 100;
constexpr TimeUs kMaxSpan = TimeUs(7) * 24 * 3600 * 1000000;

/* Сколько устройство может молчать, оставаясь "живым": столько же, сколько в DeviceClock до нового сегмента. */
constexpr TimeUs kHoldUs = 3000000;

/* Насколько "сейчас" может обгонять конец приёма живого устройства из-за задержки доставки. */
constexpr TimeUs kEdgeSlackUs = 500000;

/* Экран диаграмм тёмный всегда, как у логического анализатора, независимо от темы системы. */
const QColor kBackground(0x1b, 0x1d, 0x21);
const QColor kPanel(0x23, 0x26, 0x2b);
const QColor kSelected(0x2f, 0x3b, 0x52);
const QColor kGrid(0x30, 0x34, 0x3b);
const QColor kText(0xd0, 0xd3, 0xd8);
const QColor kDim(0x84, 0x89, 0x92);
const QColor kGap(0x5a, 0x5e, 0x66);
const QColor kRestart(0xe0, 0x6c, 0x75);
const QColor kCursor[2] = {QColor(0xff, 0xd2, 0x4a), QColor(0x4a, 0xd2, 0xff)};

const QColor kPalette[] = {
    QColor(0x6c, 0xc0, 0x4a), QColor(0x4a, 0xa3, 0xf0), QColor(0xf0, 0xa0, 0x4a), QColor(0xc6, 0x78, 0xdd),
    QColor(0x56, 0xc7, 0xc1), QColor(0xe5, 0xc0, 0x7b), QColor(0xe0, 0x6c, 0x75), QColor(0x9a, 0xa0, 0xa6),
};

/* Цвета состояний хорошо различимы на тёмном фоне; значение выбирает номер по кругу. */
const QColor kStatePalette[] = {
    QColor(0x4a, 0xa3, 0xf0), QColor(0x6c, 0xc0, 0x4a), QColor(0xf0, 0xa0, 0x4a), QColor(0xc6, 0x78, 0xdd),
    QColor(0x56, 0xc7, 0xc1), QColor(0xe0, 0x6c, 0x75), QColor(0xf0, 0xe0, 0x4a), QColor(0xe8, 0x7a, 0xc0),
    QColor(0xb8, 0x86, 0x5a), QColor(0x7a, 0x8c, 0xff),
};
constexpr int kStatePaletteSize = static_cast<int>(sizeof(kStatePalette) / sizeof(kStatePalette[0]));
const QColor kStateZero(0x6e, 0x73, 0x7b);

template <class Event>
QPoint eventPos(const Event *event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->position().toPoint();
#else
    return event->pos();
#endif
}

TimeUs floorTo(const TimeUs t, const TimeUs step)
{
    const TimeUs q = t / step;

    return ((t % step) < 0 ? q - 1 : q) * step;
}

/* Значение так, как оно пишется внутри полосы: имя из словаря без числа в скобках. */
QString shortValue(const SignalInfo &signal, const qint64 value)
{
    if (signal.kind == ValueKind::Enum && signal.dict) {
        const QString name = signal.dict->nameOf(value);

        if (!name.isEmpty()) {
            return name;
        }
    }

    return Registry::formatValue(signal, value);
}

/*
 * Значение, по которому выбирается цвет полосы. У enum - само значение. У строки - её номер
 * плюс один (первая строка таблицы не должна стать серой "нулём"); пустая строка - 0, серая.
 */
qint64 stateColorKey(const SignalInfo &signal, const qint64 value)
{
    if (signal.kind != ValueKind::Text) {
        return value;
    }

    if (!signal.texts || signal.texts->at(value).isEmpty()) {
        return 0;
    }

    return value >= 0 ? value + 1 : 0;
}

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

/*
 * timeToX для циклов по отрезкам луча: геометрия считается один раз, а не на
 * каждый отсчёт. Те же формула, пределы и округление до пикселя.
 */
class XMap
{
public:
    XMap(const QRect &plot, const TimeUs start, const TimeUs span)
        : m_start(start), m_left(plot.left()), m_scale(static_cast<double>(plot.width()) / static_cast<double>(span)),
          m_lo(plot.left() - 16.0), m_hi(plot.right() + 16.0)
    {
    }

    int operator()(const TimeUs t) const
    {
        const double x = m_left + static_cast<double>(t - m_start) * m_scale;

        return static_cast<int>(std::lround(qBound(m_lo, x, m_hi)));
    }

private:
    TimeUs m_start;
    double m_left;
    double m_scale;
    double m_lo;
    double m_hi;
};

/* Прямоугольник в список; вплотную или внахлёст к последнему той же высоты - сливается с ним. */
void appendMerged(QVector<QRect> &rects, const QRect &rect)
{
    if (!rects.isEmpty()) {
        QRect &last = rects.last();

        if (last.top() == rect.top() && last.height() == rect.height() && rect.left() <= last.right() + 1
            && rect.right() >= last.left()) {
            last.setRight(qMax(last.right(), rect.right()));
            return;
        }
    }

    rects.append(rect);
}

/* Заливка списка прямоугольников одним вызовом; перо и кисть рисовальщика остаются прежними. */
void fillRects(QPainter &p, const QVector<QRect> &rects, const QBrush &brush)
{
    if (rects.isEmpty()) {
        return;
    }

    const QPen pen = p.pen();
    const QBrush old = p.brush();

    p.setPen(Qt::NoPen);
    p.setBrush(brush);
    p.drawRects(rects);
    p.setPen(pen);
    p.setBrush(old);
}

/*
 * Одна строка текста по вертикальному центру rect от его левого края (или до правого,
 * если задана ширина текста advance). drawText с прямоугольником и выравниванием
 * заново раскладывает строку на каждый вызов и на кадр с двадцатью лучами стоил
 * миллисекунды; по точке базовой линии - то же место, в разы дешевле.
 */
void drawTextLine(QPainter &p, const QFontMetrics &fm, const QRect &rect, const QString &text, const int advance = -1)
{
    const int y = rect.top() + (rect.height() - fm.height()) / 2 + fm.ascent();
    const int x = (advance < 0) ? rect.left() : rect.right() + 1 - advance;

    p.drawText(x, y, text);
}

/*
 * Длительность для надписи масштаба: до трёх значащих цифр в самой крупной единице,
 * в которой выходит не меньше единицы, - "500 мкс", "20 мс", "1.5 мин", "12 ч".
 * У formatDuration минуты и часы пишутся как "1:30", а для масштаба нужны единицы.
 */
QString formatScaleDuration(const TimeUs us)
{
    struct Unit {
        TimeUs size;
        const char *name;
    };

    static const Unit units[] = {
        {TimeUs(3600) * 1000000, "ч"}, {TimeUs(60) * 1000000, "мин"}, {1000000, "с"}, {1000, "мс"}, {1, "мкс"},
    };

    for (const Unit &unit : units) {
        if (us < unit.size && unit.size > 1) {
            continue;
        }

        const double value = static_cast<double>(us) / static_cast<double>(unit.size);
        const int decimals = value >= 100.0 ? 0 : (value >= 10.0 ? 1 : 2);
        QString text = QString::number(value, 'f', decimals);

        /* Незначащие нули дроби не пишем: "2 с", а не "2.00 с". */
        if (text.contains(QLatin1Char('.'))) {
            while (text.endsWith(QLatin1Char('0'))) {
                text.chop(1);
            }

            if (text.endsWith(QLatin1Char('.'))) {
                text.chop(1);
            }
        }

        return text + QLatin1Char(' ') + QString::fromUtf8(unit.name);
    }

    return QString();
}

} // namespace

QColor stateValueColor(const qint64 value)
{
    if (value == 0) {
        return kStateZero;
    }

    /* Остаток знаковый и по модулю меньше n: вычитание единицы из самого value переполнилось бы. */
    const qint64 n = kStatePaletteSize;

    return kStatePalette[(value % n + n - 1) % n];
}

QRect stateLabelRect(const QRect &box, const QRect &visible)
{
    const int left = qMax(box.left(), visible.left()) + 4;
    const int right = qMin(box.right(), visible.right()) - 3;

    return QRect(QPoint(left, box.top()), QPoint(right, box.bottom()));
}

QString WaveformView::signalMimeType()
{
    return QStringLiteral("application/x-unimon-signals");
}

WaveformView::WaveformView(Registry *registry, QWidget *parent) : QWidget(parent), m_registry(registry)
{
    setMouseTracking(true);
    setAcceptDrops(true);
    setFocusPolicy(Qt::StrongFocus);

    m_scroll = new QScrollBar(Qt::Vertical, this);
    m_scroll->setSingleStep(kRowHeight);
    connect(m_scroll, &QScrollBar::valueChanged, this, [this] { update(); });

    m_hscroll = new QScrollBar(Qt::Horizontal, this);
    m_hscroll->setObjectName(QStringLiteral("timeScroll"));
    m_hscrollHeight = m_hscroll->sizeHint().height();
    connect(m_hscroll, &QScrollBar::valueChanged, this, &WaveformView::onHScroll);
    connect(m_hscroll, &QScrollBar::actionTriggered, this, &WaveformView::onHScrollAction);
    connect(m_hscroll, &QScrollBar::sliderReleased, this, [this] { updateHScroll(); });

    setMinimumSize(kNameWidth + 200, kRuler + 3 * kRowHeight + m_hscrollHeight);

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
    TimeUs start = now - m_viewSpan;

    /*
     * Пока часы идут, начало окна кратно длительности пикселя (с округлением до
     * микросекунды): от кадра к кадру картинка сдвигается на целое число пикселей,
     * и все края сдвигаются одинаково. Без этого каждый край округлялся до пикселя
     * сам по себе, и соседние края то сходились, то расходились на пиксель.
     * Остановленные часы - другое дело: правый край стоит ровно на остановке.
     * Мельче микросекунды на пиксель квантовать нечем.
     */
    if (m_registry->clockRunning()) {
        const double pixel = static_cast<double>(m_viewSpan) / plotRect().width();

        if (pixel >= 1.0) {
            start = static_cast<TimeUs>(std::llround(std::floor(static_cast<double>(start) / pixel) * pixel));
        }
    }

    /* Левее нуля данных нет: в начале захвата окно стоит и заполняется слева направо. */
    m_viewStart = qMax<TimeUs>(0, start);
}

void WaveformView::onAboutToReset()
{
    /* Номера сигналов после сброса раздаются заново: луч ждёт сигнал и находит его по пути. */
    for (Trace &trace : m_traces) {
        trace.signal = -1;
    }

    m_spanCache.clear();
    m_runs.clear();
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
    const int top = rowTop(row);

    return top + rowHeight(m_traces[row]) > kRuler && top <= plotRect().bottom();
}

void WaveformView::addSignals(const QStringList &paths, int row)
{
    if (row < 0 || row > m_traces.size()) {
        row = m_traces.size();
    }

    bool changed = false;

    for (const QString &path : paths) {
        const bool present = std::any_of(m_traces.cbegin(), m_traces.cend(),
                                         [&path](const Trace &t) { return t.path == path; });

        if (path.isEmpty() || present) {
            continue;
        }

        Trace trace;

        trace.path = path;
        trace.signal = m_registry->findSignal(path);
        trace.color = m_nextColor++;

        /* Выбранный луч остаётся выбранным, даже если новые встали выше него. */
        if (m_selected >= row) {
            m_selected++;
        }

        m_traces.insert(row++, trace);
        changed = true;
    }

    if (changed) {
        /* Номера строк сдвинулись: взятый за имя луч уже не тот. */
        cancelRowDrag();
        updateScrollBar();
        update();
        emit tracesChanged();
    }
}

void WaveformView::removeTrace(const int row)
{
    if (row < 0 || row >= m_traces.size()) {
        return;
    }

    cancelRowDrag();
    m_traces.remove(row);

    /* Убрали луч выше выбранного - выбор едет вместе со своим лучом; убрали сам выбранный - выбран следующий. */
    if (row < m_selected) {
        m_selected--;
    }

    m_selected = qMin(m_selected, m_traces.size() - 1);
    updateScrollBar();
    update();
    emit tracesChanged();
}

void WaveformView::removeSignal(const QString &path)
{
    for (int row = 0; row < m_traces.size(); row++) {
        if (m_traces[row].path == path) {
            removeTrace(row);
            return;
        }
    }
}

void WaveformView::clearTraces()
{
    if (m_traces.isEmpty()) {
        return;
    }

    cancelRowDrag();
    m_traces.clear();
    m_selected = -1;
    updateScrollBar();
    update();
    emit tracesChanged();
}

QStringList WaveformView::tracePaths() const
{
    QStringList paths;

    for (const Trace &t : m_traces) {
        paths.append(t.path);
    }

    return paths;
}

QVector<TraceConfig> WaveformView::traceConfigs() const
{
    QVector<TraceConfig> configs;

    configs.reserve(m_traces.size());

    for (const Trace &t : m_traces) {
        TraceConfig config;

        config.path = t.path;
        config.style = t.style;
        config.color = t.color;
        configs.append(config);
    }

    return configs;
}

void WaveformView::setTraceConfigs(const QVector<TraceConfig> &configs)
{
    const bool hadTraces = !m_traces.isEmpty();
    QVector<Trace> traces;
    int nextColor = 0;

    for (const TraceConfig &config : configs) {
        const bool present = std::any_of(traces.cbegin(), traces.cend(),
                                         [&config](const Trace &t) { return t.path == config.path; });

        if (config.path.isEmpty() || present) {
            continue;
        }

        Trace trace;

        trace.path = config.path;
        trace.style = config.style;
        trace.color = config.color;
        trace.signal = m_registry->findSignal(config.path);
        nextColor = qMax(nextColor, config.color + 1);
        traces.append(trace);
    }

    /* Свободные номера выдаются после всех заданных: цвета лучей не должны совпасть случайно. */
    for (Trace &trace : traces) {
        if (trace.color < 0) {
            trace.color = nextColor++;
        }
    }

    cancelRowDrag();
    m_traces = traces;
    m_nextColor = nextColor;
    m_selected = -1;
    updateScrollBar();
    update();

    if (hadTraces || !m_traces.isEmpty()) {
        emit tracesChanged();
    }
}

void WaveformView::setTraceStyle(const int row, const TraceStyle style)
{
    if (row < 0 || row >= m_traces.size() || m_traces[row].style == style) {
        return;
    }

    m_traces[row].style = style;
    updateScrollBar();
    update();
    emit tracesChanged();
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
    m_viewStart = start;
    m_viewSpan = qBound(kMinSpan, span, kMaxSpan);
    updateHScroll();
    updateScale();
    update();
}

void WaveformView::setViewSpan(const TimeUs span)
{
    m_viewSpan = qBound(kMinSpan, span, kMaxSpan);

    if (m_follow) {
        followTo(m_registry->now());
    }

    updateHScroll();
    updateScale();
    update();
}

void WaveformView::zoomBy(const double factor)
{
    zoomAround(m_viewStart + m_viewSpan / 2, factor);
}

void WaveformView::zoomAround(const TimeUs anchor, const double factor)
{
    const TimeUs span = qBound(kMinSpan, static_cast<TimeUs>(std::llround(static_cast<double>(m_viewSpan) * factor)),
                               kMaxSpan);

    /* При слежении правый край стоит на текущем моменте, меняется только глубина. */
    if (!m_follow) {
        const double ratio = static_cast<double>(span) / static_cast<double>(m_viewSpan);

        m_viewStart = anchor - static_cast<TimeUs>(std::llround(static_cast<double>(anchor - m_viewStart) * ratio));
    }

    m_viewSpan = span;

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

    for (const Trace &trace : m_traces) {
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

    const TimeUs span = qMax(kMinSpan, now - first);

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

QRect WaveformView::plotRect() const
{
    return QRect(kNameWidth, kRuler, qMax(1, width() - kNameWidth - m_scroll->width()),
                 qMax(1, height() - kRuler - m_hscrollHeight));
}

double WaveformView::timeToX(const TimeUs t) const
{
    const QRect plot = plotRect();
    const double x = plot.left()
                     + static_cast<double>(t - m_viewStart) * plot.width() / static_cast<double>(m_viewSpan);

    /* Далеко за краями координаты всё равно не видны, а рисованию огромные числа вредят. */
    return qBound(plot.left() - 16.0, x, plot.right() + 16.0);
}

TimeUs WaveformView::xToTime(const int x) const
{
    const QRect plot = plotRect();

    return m_viewStart
           + static_cast<TimeUs>(std::llround(static_cast<double>(x - plot.left()) * static_cast<double>(m_viewSpan)
                                              / plot.width()));
}

TimeUs WaveformView::usPerPixel() const
{
    return qMax<TimeUs>(1, m_viewSpan / plotRect().width());
}

TraceStyle WaveformView::effectiveStyle(const Trace &trace) const
{
    const ValueKind kind = trace.signal >= 0 ? m_registry->signal(trace.signal).kind : ValueKind::Unsigned;

    /* У строк числа нет: кривая и импульсы бессмысленны, строки всегда показываются состояниями. */
    if (kind == ValueKind::Text) {
        return TraceStyle::State;
    }

    if (trace.style != TraceStyle::Auto) {
        return trace.style;
    }

    /* Бит - импульсы, число с плавающей точкой - кривая, остальное (перечисления, целые) - состояния. */
    switch (kind) {
    case ValueKind::Bool:
        return TraceStyle::Bit;
    case ValueKind::Float:
        return TraceStyle::Analog;
    case ValueKind::Unsigned:
    case ValueKind::Signed:
    case ValueKind::Enum:
    case ValueKind::Text:
        break;
    }

    return TraceStyle::State;
}

int WaveformView::rowHeight(const Trace &trace) const
{
    return effectiveStyle(trace) == TraceStyle::Analog ? kAnalogRowHeight : kRowHeight;
}

int WaveformView::rowTop(const int row) const
{
    int y = kRuler - m_scroll->value();

    for (int i = 0; i < row; i++) {
        y += rowHeight(m_traces[i]);
    }

    return y;
}

int WaveformView::rowAt(const int y) const
{
    int top = kRuler - m_scroll->value();

    if (y < kRuler) {
        return -1;
    }

    for (int i = 0; i < m_traces.size(); i++) {
        const int h = rowHeight(m_traces[i]);

        if (y >= top && y < top + h) {
            return i;
        }

        top += h;
    }

    return -1;
}

int WaveformView::contentHeight() const
{
    int h = 0;

    for (const Trace &t : m_traces) {
        h += rowHeight(t);
    }

    return h;
}

void WaveformView::updateScrollBar()
{
    const int page = qMax(1, height() - kRuler - m_hscrollHeight);
    const int w = m_scroll->sizeHint().width();

    m_scroll->setGeometry(width() - w, kRuler, w, page);
    m_scroll->setPageStep(page);
    m_scroll->setRange(0, qMax(0, contentHeight() - page));

    /* Полоса по времени стоит под графиком и вертикальную не задевает. */
    m_hscroll->setGeometry(kNameWidth, qMax(0, height() - m_hscrollHeight), qMax(1, width() - kNameWidth - w),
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
    const TimeUs now = m_follow ? m_viewStart + m_viewSpan : m_registry->now();
    const TimeUs lo = qMin<TimeUs>(0, m_viewStart);
    const TimeUs hi = qMax(now, m_viewStart + m_viewSpan);
    const TimeUs total = hi - lo;
    int page = kScrollUnits;
    int maximum = 0;
    int value = 0;

    if (total > m_viewSpan) {
        page = qBound(1, static_cast<int>(std::llround(static_cast<double>(kScrollUnits) * static_cast<double>(m_viewSpan)
                                                       / static_cast<double>(total))),
                      kScrollUnits - 1);
        maximum = kScrollUnits - page;
        value = qBound(0, static_cast<int>(std::llround(static_cast<double>(m_viewStart - lo) * maximum
                                                        / static_cast<double>(total - m_viewSpan))),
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
    TimeUs delta = 0;
    int sign = 1;

    switch (action) {
    case QAbstractSlider::SliderSingleStepAdd:
        delta = m_viewSpan / 10;
        break;
    case QAbstractSlider::SliderSingleStepSub:
        delta = m_viewSpan / 10;
        sign = -1;
        break;
    case QAbstractSlider::SliderPageStepAdd:
        delta = m_viewSpan * 9 / 10;
        break;
    case QAbstractSlider::SliderPageStepSub:
        delta = m_viewSpan * 9 / 10;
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

    const TimeUs last = m_hscrollHi - m_viewSpan;

    if (last < m_hscrollLo) {
        return;
    }

    m_hscrollBusy = true;
    setFollow(false);
    m_hscrollBusy = false;

    m_viewStart = qBound(m_hscrollLo, m_viewStart + sign * delta, last);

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
    const TimeUs start = (value >= m_hscrollMax)
                             ? m_hscrollHi - m_viewSpan
                             : m_hscrollLo
                                   + static_cast<TimeUs>(std::llround(static_cast<double>(value)
                                                                      * static_cast<double>(m_hscrollHi - m_hscrollLo - m_viewSpan)
                                                                      / m_hscrollMax));

    /* Выключаясь, слежение пересчитало бы полосу и подвинуло ползунок из-под руки. */
    m_hscrollBusy = true;
    setFollow(false);
    m_hscrollBusy = false;

    m_viewStart = start;

    if (m_hover) {
        m_hoverTime = xToTime(m_hoverX);
        updateStatus();
    }

    update();
}

const QVector<AxisSpan> &WaveformView::spansFor(const int device, const TimeUs now)
{
    auto it = m_spanCache.find(device);

    if (it == m_spanCache.end()) {
        it = m_spanCache.insert(device, axisSpans(m_registry->device(device).clock, m_mode, now, kHoldUs));
    }

    return it.value();
}

TimeUs WaveformView::snapToEdge(const TimeUs t) const
{
    const auto reach = static_cast<TimeUs>(static_cast<double>(m_viewSpan) * kSnapPx / plotRect().width());
    TimeUs best = t;
    TimeUs bestDistance = std::numeric_limits<TimeUs>::max();

    /* Липнем только к тому, что видно: луч, прокрученный за край, курсор притягивать не должен. */
    for (int row = 0; row < m_traces.size(); row++) {
        const Trace &trace = m_traces[row];

        if (trace.signal < 0 || !rowVisible(row)) {
            continue;
        }

        const SignalInfo &s = m_registry->signal(trace.signal);
        const TraceReader reader(s.series, m_registry->device(m_registry->group(s.group).device).clock, m_mode);
        TimeUs edge = 0;

        if (nearestEdge(reader, t, reach, edge) && qAbs(edge - t) < bestDistance) {
            bestDistance = qAbs(edge - t);
            best = edge;
        }
    }

    return best;
}

void WaveformView::resolve(const int signalId)
{
    const QString &path = m_registry->signal(signalId).path;

    for (Trace &trace : m_traces) {
        if (trace.signal < 0 && trace.path == path) {
            trace.signal = signalId;
            update();
        }
    }
}

bool WaveformView::wallActive() const
{
    /* Без начала захвата по часам ПК время суток не из чего получить: шкала остаётся "от начала". */
    return m_wallClock && m_registry->originWallMs() > 0;
}

TimeUs WaveformView::labelOffset() const
{
    if (!wallActive()) {
        return 0;
    }

    const qint64 originMs = m_registry->originWallMs();

    /* Подписи - время суток: считаем от местной полуночи того дня, когда начат захват. */
    return static_cast<TimeUs>(QDateTime::fromMSecsSinceEpoch(originMs).time().msecsSinceStartOfDay()) * 1000;
}

WaveformView::RulerScale WaveformView::rulerScale() const
{
    RulerScale scale;
    const int width = plotRect().width();

    scale.offset = labelOffset();
    scale.ticks = chooseTicks(m_viewSpan, width, kMinLabelPx);

    if (wallActive()) {
        /*
         * Подпись реального времени длиннее: расстояние между делениями берётся по
         * самой длинной подписи, какая бывает при шаге не крупнее найденного.
         */
        QString sample = QStringLiteral("00:00:00");
        const int digits = axisDecimals(scale.ticks.majorStep);

        if (digits > 0) {
            sample += QLatin1Char('.') + QString(digits, QLatin1Char('0'));
        }

        const int minLabel = qMax(kMinLabelPx, QFontMetrics(font()).horizontalAdvance(sample) + kLabelGapPx);

        scale.ticks = chooseTicks(m_viewSpan, width, minLabel);
    }

    scale.valid = scale.ticks.minorStep > 0 && scale.ticks.majorStep > 0 && m_viewSpan / scale.ticks.minorStep <= 4000;

    return scale;
}

QVector<TimeUs> WaveformView::majorTicks() const
{
    QVector<TimeUs> result;
    const RulerScale scale = rulerScale();

    if (!scale.valid) {
        return result;
    }

    const TimeUs end = m_viewStart + m_viewSpan;

    for (TimeUs u = floorTo(m_viewStart + scale.offset, scale.ticks.majorStep); u - scale.offset <= end;
         u += scale.ticks.majorStep) {
        if (u - scale.offset >= m_viewStart) {
            result.append(u - scale.offset);
        }
    }

    return result;
}

QStringList WaveformView::majorTickLabels() const
{
    const RulerScale scale = rulerScale();
    QStringList labels;

    for (const TimeUs t : majorTicks()) {
        labels.append(tickLabel(t + scale.offset, scale.ticks.majorStep));
    }

    return labels;
}

QString WaveformView::scaleText() const
{
    const RulerScale scale = rulerScale();
    const QString window = QStringLiteral("окно %1").arg(formatScaleDuration(m_viewSpan));

    /* Деления не рисуются (график в несколько пикселей): цену деления назвать нельзя. */
    if (!scale.valid) {
        return window;
    }

    return QStringLiteral("%1/дел · %2").arg(formatScaleDuration(scale.ticks.majorStep), window);
}

void WaveformView::updateScale()
{
    const QString text = scaleText();

    if (text != m_scale) {
        m_scale = text;
        emit scaleChanged(text);
    }
}

QString WaveformView::wallDate(const TimeUs t) const
{
    const qint64 ms = m_registry->originWallMs() + floorTo(t, 1000) / 1000;

    return QDateTime::fromMSecsSinceEpoch(ms).date().toString(QStringLiteral("dd.MM"));
}

/* u - время подписи (t + offset); на полночь приходится деление, кратное суткам. */
QString WaveformView::tickLabel(const TimeUs u, const TimeUs majorStep) const
{
    if (!wallActive()) {
        return formatAxisTime(u, majorStep);
    }

    if (floorTo(u, kDayUs) == u) {
        return wallDate(u - labelOffset());
    }

    return formatClockTime(u, majorStep);
}

bool WaveformView::crossesMidnight() const
{
    const TimeUs offset = labelOffset();
    const TimeUs end = m_viewStart + m_viewSpan;

    /* Захват начался в пределах суток (offset < сутки): перешёл полночь, когда offset + now дошёл до суток. */
    return offset + m_registry->now() >= kDayUs || floorTo(m_viewStart + offset, kDayUs) != floorTo(end + offset, kDayUs);
}

QString WaveformView::statusTime(const TimeUs t, const TimeUs step) const
{
    if (!wallActive()) {
        return formatAxisTime(t, step);
    }

    const QString clock = formatClockTime(t + labelOffset(), step);

    return crossesMidnight() ? wallDate(t) + QLatin1Char(' ') + clock : clock;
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
    }

    const QString status = parts.join(QStringLiteral("   ·   "));

    if (status != m_status) {
        m_status = status;
        emit statusChanged(status);
    }
}

void WaveformView::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const TimeUs now = m_registry->now();

    if (m_follow) {
        followTo(now);
    }

    m_spanCache.clear();

    const QRect plot = plotRect();

    p.fillRect(rect(), kBackground);
    p.fillRect(0, kRuler, kNameWidth, height() - kRuler, kPanel);

    drawRuler(p, plot);

    if (m_traces.isEmpty()) {
        p.setPen(kDim);
        p.drawText(plot, Qt::AlignCenter | Qt::TextWordWrap,
                   QStringLiteral("Перетащите сюда сигналы из дерева\nили дважды щёлкните по сигналу"));
    }

    p.save();
    p.setClipRect(0, kRuler, width(), plot.height());

    for (int row = 0; row < m_traces.size(); row++) {
        drawRow(p, row, plot, now);
    }

    p.restore();

    drawCursors(p, plot);

    p.setPen(kGrid);
    p.drawLine(kNameWidth - 1, 0, kNameWidth - 1, height());
    p.drawLine(0, kRuler - 1, width(), kRuler - 1);

    /* Место, куда встанет перетаскиваемый луч: линия между лучами во всю ширину. */
    if (m_rowDragActive && m_rowDropIndex >= 0) {
        const int y = qBound(kRuler, insertionY(m_rowDropIndex), plot.bottom());

        p.fillRect(0, y - 1, plot.right() + 1, 3, kDropLine);
    }

    /* Начало захвата по часам ПК может появиться само: цена деления реального времени тогда другая. */
    updateScale();
}

void WaveformView::drawRuler(QPainter &p, const QRect &plot)
{
    p.fillRect(0, 0, width(), kRuler, kPanel);

    const QString unit = wallActive() ? QStringLiteral("чч:мм:сс") : QStringLiteral("с");
    const QString title = QStringLiteral("%1, %2").arg(
        m_mode == TimeMode::Device ? QStringLiteral("время устройств") : QStringLiteral("время ПК"), unit);

    p.setPen(kDim);

    if (m_wallClock && !wallActive()) {
        /* Реальное время выбрано, но начала захвата по часам ПК нет: шкала от начала, и это сказано прямо. */
        p.drawText(QRect(8, 1, kNameWidth - 16, 13), Qt::AlignVCenter | Qt::AlignLeft, title);
        p.setPen(kRestart);
        p.drawText(QRect(8, 14, kNameWidth - 16, 13), Qt::AlignVCenter | Qt::AlignLeft,
                   QStringLiteral("реальное время неизвестно"));
    } else {
        p.drawText(QRect(8, 0, kNameWidth - 16, kRuler), Qt::AlignVCenter | Qt::AlignLeft, title);
    }

    const RulerScale scale = rulerScale();

    if (!scale.valid) {
        return;
    }

    const TimeUs end = m_viewStart + m_viewSpan;

    p.save();
    p.setClipRect(plot.left(), 0, plot.width(), height());

    /* Деления считаются во "времени подписи" u = t + offset: в реальном времени они стоят на круглых часах и минутах. */
    for (TimeUs u = floorTo(m_viewStart + scale.offset, scale.ticks.minorStep); u - scale.offset <= end;
         u += scale.ticks.minorStep) {
        const int x = static_cast<int>(std::lround(timeToX(u - scale.offset)));
        const bool major = (floorTo(u, scale.ticks.majorStep) == u);

        if (major) {
            p.setPen(kGrid);
            p.drawLine(x, kRuler, x, plot.bottom());
            p.setPen(kDim);
            p.drawLine(x, kRuler - 10, x, kRuler - 1);
            p.setPen(kText);
            p.drawText(x + 4, kRuler - 10, tickLabel(u, scale.ticks.majorStep));
        } else {
            p.setPen(kDim);
            p.drawLine(x, kRuler - 4, x, kRuler - 1);
        }
    }

    p.restore();
}

QString WaveformView::valueLabel(const SignalInfo &s, const QVector<AxisSpan> &spans, const TraceReader &reader) const
{
    /* Значение рядом с именем: под указателем мыши, иначе в X1, иначе на правом краю окна. */
    TimeUs at = m_hover ? m_hoverTime : (m_cursorSet[0] ? m_cursor[0] : m_viewStart + m_viewSpan);
    qint64 value = 0;

    /*
     * Правый край при слежении - это "сейчас", а приём живого устройства
     * кончается на задержку раньше: берём последнее, что от него известно.
     */
    if (!spans.isEmpty() && at > spans.last().end && at - spans.last().end <= kEdgeSlackUs) {
        at = spans.last().end;
    }

    return valueAtTime(reader, spans, at, value) ? shortValue(s, value) : QStringLiteral("—");
}

QString WaveformView::traceValueText(const int row)
{
    if (row < 0 || row >= m_traces.size()) {
        return QString();
    }

    const Trace &trace = m_traces[row];

    if (trace.signal < 0) {
        return QStringLiteral("ожидается");
    }

    const SignalInfo &s = m_registry->signal(trace.signal);
    const int deviceId = m_registry->group(s.group).device;
    const TraceReader reader(s.series, m_registry->device(deviceId).clock, m_mode);

    return valueLabel(s, spansFor(deviceId, m_registry->now()), reader);
}

void WaveformView::drawRow(QPainter &p, const int row, const QRect &plot, const TimeUs now)
{
    Trace &trace = m_traces[row];
    const int top = rowTop(row);
    const int h = rowHeight(trace);

    if (top + h < kRuler || top > height()) {
        return;
    }

    const QRect r(plot.left(), top, plot.width(), h);
    const QColor color = kPalette[trace.color % static_cast<int>(sizeof(kPalette) / sizeof(kPalette[0]))];
    QString valueText;
    QString scaleText;

    if (row == m_selected) {
        p.fillRect(0, top, kNameWidth, h, kSelected);
    }

    if (trace.signal >= 0) {
        const SignalInfo &s = m_registry->signal(trace.signal);
        const int deviceId = m_registry->group(s.group).device;
        const QVector<AxisSpan> &spans = spansFor(deviceId, now);
        const TraceReader reader(s.series, m_registry->device(deviceId).clock, m_mode);

        /* Пересечение с уже заданным отсечением: строка, наполовину ушедшая под шкалу, на шкале не рисуется. */
        p.save();
        p.setClipRect(r, Qt::IntersectClip);

        for (int k = 1; k < spans.size(); k++) {
            const double x0 = timeToX(spans[k - 1].end);
            const double x1 = timeToX(spans[k].start);

            /* Перерыв приёма: что было с сигналом в это время, неизвестно. */
            if (x1 - x0 >= 1.0) {
                p.fillRect(QRectF(x0, top + 1, x1 - x0, h - 1), QBrush(kGap, Qt::BDiagPattern));
            }

            if (spans[k].epoch != spans[k - 1].epoch) {
                p.setPen(QPen(kRestart, 1, Qt::DashLine));
                p.drawLine(QPointF(x1, top), QPointF(x1, top + h));
            }
        }

        collectRuns(reader, spans, m_viewStart, m_viewStart + m_viewSpan, usPerPixel(), m_runs);

        switch (effectiveStyle(trace)) {
        case TraceStyle::Bit:
            drawBit(p, r, color);
            break;
        case TraceStyle::Analog:
            drawAnalog(p, r, color, s, scaleText);
            break;
        case TraceStyle::Auto:
        case TraceStyle::State:
            drawState(p, r, color, s);
            break;
        }
        p.restore();

        valueText = valueLabel(s, spans, reader);
    } else {
        valueText = QStringLiteral("ожидается");
    }

    const QFontMetrics fm(p.font());
    const int valueAdvance = fm.horizontalAdvance(valueText);
    const int valueWidth = qMin(valueAdvance, kNameWidth / 2);
    const QRect nameRect(8, top, kNameWidth - 24 - valueWidth, kRowHeight);
    const QRect valueRect(kNameWidth - 8 - valueWidth, top, valueWidth, kRowHeight);

    /* Имя меняется редко, а укорачивание - та же раскладка текста: пересчитываем, только если сменилась ширина. */
    if (trace.elidedWidth != nameRect.width()) {
        trace.elidedWidth = nameRect.width();
        trace.elidedName = fm.elidedText(trace.path, Qt::ElideLeft, nameRect.width());
    }

    p.setPen(trace.signal >= 0 ? color : kDim);
    drawTextLine(p, fm, nameRect, trace.elidedName);

    p.setPen(trace.signal >= 0 ? kText : kDim);

    if (valueAdvance <= valueWidth) {
        drawTextLine(p, fm, valueRect, valueText, valueAdvance);
    } else {
        const QString elided = fm.elidedText(valueText, Qt::ElideRight, valueWidth);

        drawTextLine(p, fm, valueRect, elided, fm.horizontalAdvance(elided));
    }

    if (!scaleText.isEmpty()) {
        p.setPen(kDim);
        p.drawText(8, top + kRowHeight - 4 + fm.ascent(), fm.elidedText(scaleText, Qt::ElideRight, kNameWidth - 16));
    }

    p.setPen(kGrid);
    p.drawLine(0, top + h - 1, width(), top + h - 1);
}

void WaveformView::drawBit(QPainter &p, const QRect &r, const QColor &color)
{
    const int yHigh = r.top() + 6;
    const int yLow = r.bottom() - 6;
    QColor fill = color;
    QColor dense = color;
    bool havePrev = false;
    TimeUs prevEnd = 0;
    int prevY = yLow;

    fill.setAlpha(55);
    dense.setAlpha(150);

    const XMap xOf(plotRect(), m_viewStart, m_viewSpan);

    /*
     * Плашки, линии и заливки копятся и рисуются по одному вызову на вид: вызов на
     * пиксель стоил больше всего кадра. Порядок меняется лишь там, где линия
     * касается чужой заливки, - линия теперь всегда сверху.
     */
    QVector<QRect> &highs = m_rects;
    QVector<QRect> &plates = m_plates;
    QVector<QLine> &lines = m_lines;

    highs.clear();
    plates.clear();
    lines.clear();

    for (const TraceRun &run : m_runs) {
        const int x0 = xOf(run.start);
        const int x1 = qMax(x0 + 1, xOf(run.end));
        const bool joined = havePrev && prevEnd == run.start;
        int y = (run.last != 0) ? yHigh : yLow;

        if (run.samples == 1) {
            if (run.first != 0) {
                highs.append(QRect(x0, yHigh, x1 - x0, yLow - yHigh));
            }

            if (joined && prevY != y) {
                lines.append(QLine(x0, prevY, x0, y));
            }

            lines.append(QLine(x0, y, x1, y));
        } else {
            /* Переключений больше, чем пикселей: сплошная плашка; соседние плашки сливаются в одну. */
            appendMerged(plates, QRect(x0, yHigh, x1 - x0, yLow - yHigh + 1));
        }

        havePrev = true;
        prevEnd = run.end;
        prevY = y;
    }

    fillRects(p, highs, fill);
    fillRects(p, plates, dense);
    p.setPen(color);
    p.drawLines(lines);
}

void WaveformView::drawState(QPainter &p, const QRect &r, const QColor &color, const SignalInfo &signal)
{
    const int y0 = r.top() + 4;
    const int boxHeight = kRowHeight - 9;
    const QFontMetrics fm(p.font());

    /* У enum и строк цвет даёт значение, чтобы одно состояние одинаково читалось на всех лучах. */
    const bool byValue = signal.kind == ValueKind::Enum || signal.kind == ValueKind::Text;
    const XMap xOf(plotRect(), m_viewStart, m_viewSpan);
    const QBrush denseBrush(color, Qt::Dense4Pattern);

    /* Плотные отрезки идут подряд: копятся в одну штриховку и рисуются перед следующей полосой, порядок не меняется. */
    QVector<QRect> &dense = m_plates;

    dense.clear();

    for (const TraceRun &run : m_runs) {
        const int x0 = xOf(run.start);
        const int x1 = qMax(x0 + 1, xOf(run.end));
        const QRect box(x0, y0, x1 - x0, boxHeight);

        if (run.samples > 1) {
            appendMerged(dense, box);
            continue;
        }

        fillRects(p, dense, denseBrush);
        dense.clear();

        const QColor boxColor = byValue ? stateValueColor(stateColorKey(signal, run.first)) : color;

        /* Полоса в пиксель шириной - это одна рамка без нутра: закрашиваем её сразу, без рамки поверх заливки. */
        if (box.width() <= 1) {
            p.fillRect(x0, y0, 2, boxHeight + 1, boxColor);
            continue;
        }

        QColor fill = boxColor;

        fill.setAlpha(45);
        p.fillRect(box, fill);
        p.setPen(boxColor);
        p.drawRect(box);

        const QRect label = stateLabelRect(box, r);

        if (label.width() >= 9) {
            const QString text = shortValue(signal, run.first);
            const int advance = fm.horizontalAdvance(text);

            p.setPen(kText);

            if (advance <= label.width()) {
                drawTextLine(p, fm, label, text);
            } else {
                drawTextLine(p, fm, label, fm.elidedText(text, Qt::ElideRight, label.width()));
            }
        }
    }

    fillRects(p, dense, denseBrush);
}

void WaveformView::drawAnalog(QPainter &p, const QRect &r, const QColor &color, const SignalInfo &signal,
                              QString &scaleText)
{
    if (m_runs.isEmpty()) {
        return;
    }

    /*
     * Всё считается числами (с масштабом и смещением): при отрицательном масштабе минимум кода
     * становится максимумом числа, поэтому границы отрезка берутся из обоих концов.
     * NaN и бесконечности в границы шкалы не входят.
     */
    double lo = std::numeric_limits<double>::infinity();
    double hi = -std::numeric_limits<double>::infinity();

    for (const TraceRun &run : m_runs) {
        for (const qint64 raw : {run.min, run.max}) {
            const double v = Registry::toNumber(signal, raw);

            if (std::isfinite(v)) {
                lo = qMin(lo, v);
                hi = qMax(hi, v);
            }
        }
    }

    const bool haveRange = lo <= hi;

    if (haveRange) {
        scaleText = QStringLiteral("%1 … %2").arg(Registry::formatNumber(signal, lo), Registry::formatNumber(signal, hi));
    }

    const int bottom = r.bottom() - 6;
    const int span = r.height() - 13;

    /* Половины - чтобы разность крайних значений у самых больших чисел не ушла в бесконечность. */
    const double halfRange = haveRange ? hi / 2.0 - lo / 2.0 : 0.0;

    /* false - значения нет (NaN или шкалы нет): рисовать нечего. +-Inf прижимаются к краю. */
    const auto yOf = [&](const double v, int &y) {
        if (std::isnan(v) || !haveRange) {
            return false;
        }

        if (halfRange <= 0.0) {
            y = r.center().y();
            return true;
        }

        const double t = qBound(0.0, (v / 2.0 - lo / 2.0) / halfRange, 1.0);

        y = bottom - static_cast<int>(std::lround(t * span));

        return true;
    };

    bool havePrev = false;
    TimeUs prevEnd = 0;
    int prevY = 0;
    const XMap xOf(plotRect(), m_viewStart, m_viewSpan);

    /*
     * Всё одного цвета и непрозрачное, порядок не важен: линии и столбики копятся и
     * рисуются двумя вызовами. По вызову на пиксель обходилось заметно дороже.
     */
    QVector<QLine> &lines = m_lines;
    QVector<QRect> &bars = m_rects;

    lines.clear();
    bars.clear();

    for (const TraceRun &run : m_runs) {
        const int x0 = xOf(run.start);
        const int x1 = qMax(x0 + 1, xOf(run.end));
        const bool joined = havePrev && prevEnd == run.start;
        int yFirst = 0;
        int yLast = 0;
        bool drawn = false;

        if (run.samples == 1) {
            if (yOf(Registry::toNumber(signal, run.first), yFirst)) {
                if (joined && prevY != yFirst) {
                    lines.append(QLine(x0, prevY, x0, yFirst));
                }

                lines.append(QLine(x0, yFirst, x1, yFirst));
                prevY = yFirst;
                drawn = true;
            }
        } else {
            int yA = 0;
            int yB = 0;
            const bool okA = yOf(Registry::toNumber(signal, run.min), yA);
            const bool okB = yOf(Registry::toNumber(signal, run.max), yB);

            /* Один из концов NaN (он лежит выше всех чисел и попадает в максимум): рисуем по второму. */
            if (okA || okB) {
                const int yTop = qMin(okA ? yA : yB, okB ? yB : yA);
                const int yBottom = qMax(okA ? yA : yB, okB ? yB : yA);

                if (joined && yOf(Registry::toNumber(signal, run.first), yFirst)) {
                    lines.append(QLine(x0, prevY, x0, yFirst));
                }

                bars.append(QRect(x0, yTop, x1 - x0, yBottom - yTop + 1));

                if (yOf(Registry::toNumber(signal, run.last), yLast)) {
                    prevY = yLast;
                } else {
                    prevY = (yTop + yBottom) / 2;
                }

                drawn = true;
            }
        }

        /* Пропущенный отсчёт разрывает линию: к следующему она не тянется. */
        havePrev = drawn;
        prevEnd = run.end;
    }

    fillRects(p, bars, color);
    p.setPen(color);
    p.drawLines(lines);
}

void WaveformView::drawCursors(QPainter &p, const QRect &plot)
{
    /* Метки за краями окна не рисуются вовсе: иначе их подписи торчали бы у края шкалы. */
    const TimeUs viewEnd = m_viewStart + m_viewSpan;
    const auto inView = [this, viewEnd](const TimeUs t) { return t >= m_viewStart && t <= viewEnd; };

    p.save();
    p.setClipRect(plot.left(), 0, plot.width(), height());

    /* Перезапуски устройств, чьи сигналы на экране: метка на шкале. */
    for (auto it = m_spanCache.cbegin(); it != m_spanCache.cend(); ++it) {
        const QVector<AxisSpan> &spans = it.value();

        for (int k = 1; k < spans.size(); k++) {
            if (spans[k].epoch == spans[k - 1].epoch || !inView(spans[k].start)) {
                continue;
            }

            const int x = static_cast<int>(std::lround(timeToX(spans[k].start)));

            p.setPen(kRestart);
            p.drawLine(x, 2, x, kRuler - 1);
            p.drawText(x + 4, 12, QStringLiteral("⟳ %1").arg(m_registry->device(it.key()).name));
        }
    }

    if (m_hover && inView(m_hoverTime)) {
        const int x = static_cast<int>(std::lround(timeToX(m_hoverTime)));

        p.setPen(QColor(255, 255, 255, 70));
        p.drawLine(x, kRuler, x, plot.bottom());
    }

    for (int i = 0; i < 2; i++) {
        if (!m_cursorSet[i] || !inView(m_cursor[i])) {
            continue;
        }

        const int x = static_cast<int>(std::lround(timeToX(m_cursor[i])));
        const QRect label(x + 1, kRuler - 14, 20, 13);

        p.setPen(kCursor[i]);
        p.drawLine(x, kRuler - 14, x, plot.bottom());
        p.fillRect(label, kCursor[i]);
        p.setPen(kBackground);
        p.drawText(label, Qt::AlignCenter, QStringLiteral("X%1").arg(i + 1));
    }

    p.restore();
}

void WaveformView::changeEvent(QEvent *event)
{
    /* Другой шрифт - другие укороченные имена и, в реальном времени, другая цена деления. */
    if (event->type() == QEvent::FontChange) {
        for (Trace &trace : m_traces) {
            trace.elidedWidth = -1;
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

void WaveformView::wheelEvent(QWheelEvent *event)
{
    const QPoint pos = eventPos(event);
    const int delta = event->angleDelta().y();

    if (delta == 0) {
        return;
    }

    if (pos.x() < kNameWidth) {
        m_scroll->setValue(m_scroll->value() - delta / 2);
        return;
    }

    /* Во время сдвига масштаб не трогаем: точка, за которую держат картинку, уехала бы из-под указателя. */
    if (m_dragging) {
        return;
    }

    /* Шаг масштаба соразмерен повороту: тачпад и точные колёса шлют много мелких событий. */
    zoomAround(xToTime(pos.x()), std::pow(0.8, delta / 120.0));
    updateStatus();
}

int WaveformView::cursorAt(const QPoint &pos) const
{
    const QRect plot = plotRect();

    if (!plot.contains(pos)) {
        return -1;
    }

    const TimeUs viewEnd = m_viewStart + m_viewSpan;
    int best = -1;
    int bestDistance = kGrabPx + 1;

    for (int i = 0; i < 2; i++) {
        if (!m_cursorSet[i] || m_cursor[i] < m_viewStart || m_cursor[i] > viewEnd) {
            continue;
        }

        const int distance = qAbs(static_cast<int>(std::lround(timeToX(m_cursor[i]))) - pos.x());

        /* Рядом оба - берётся ближайший, при равенстве X1. */
        if (distance < bestDistance) {
            bestDistance = distance;
            best = i;
        }
    }

    return best;
}

void WaveformView::setResizeCursor(const bool on)
{
    if (on) {
        if (QWidget::cursor().shape() != Qt::SizeHorCursor) {
            setCursor(Qt::SizeHorCursor);
        }
    } else if (testAttribute(Qt::WA_SetCursor)) {
        unsetCursor();
    }
}

void WaveformView::placeCursor(const int index, const int x, const bool snap)
{
    const TimeUs t = xToTime(x);

    m_cursor[index] = snap ? snapToEdge(t) : t;
    m_cursorSet[index] = true;
    updateStatus();
    update();
}

void WaveformView::mousePressEvent(QMouseEvent *event)
{
    const QPoint pos = eventPos(event);
    const int row = rowAt(pos.y());
    const bool snap = !(event->modifiers() & Qt::AltModifier);

    setFocus();

    if (pos.x() < kNameWidth) {
        m_selected = row;
        update();

        /* Нажатие только выбирает луч; взят он будет, когда указатель уйдёт по вертикали. */
        if (event->button() == Qt::LeftButton && row >= 0) {
            m_rowDrag = row;
            m_rowDragActive = false;
            m_rowDragPressY = pos.y();
            m_rowDragY = pos.y();
            m_rowDropIndex = -1;
        }

        if (event->button() == Qt::RightButton && row >= 0) {
            /* Меню забирает мышь: отпускание кнопки, которой что-то вели, придёт уже не нам. */
            cancelDrags();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            showTraceMenu(row, event->globalPosition().toPoint());
#else
            showTraceMenu(row, event->globalPos());
#endif
        }

        return;
    }

    /* Шкала времени: левая кнопка ставит X1, правая X2, и курсор можно вести, не отпуская. */
    if (pos.y() < kRuler) {
        /* Правее графика шкала над вертикальной полосой: курсор там не было бы видно. */
        if ((event->button() == Qt::LeftButton || event->button() == Qt::RightButton) && pos.x() <= plotRect().right()) {
            const int index = (event->button() == Qt::LeftButton) ? 0 : 1;

            placeCursor(index, pos.x(), snap);
            m_dragCursor = index;
            m_dragCursorButton = event->button();
            m_cursorGrabX = pos.x();
            m_nextCursor = index ^ 1;
            setResizeCursor(true);
        }

        return;
    }

    if (event->button() == Qt::LeftButton) {
        const int grabbed = cursorAt(pos);

        if (grabbed >= 0) {
            m_dragCursor = grabbed;
            m_dragCursorButton = Qt::LeftButton;
            m_cursorGrabX = pos.x();
            return;
        }

        m_dragging = true;
        m_dragMoved = false;
        m_dragStartX = pos.x();
        m_dragStartView = m_viewStart;
    } else if (event->button() == Qt::RightButton) {
        placeCursor(m_nextCursor, pos.x(), snap);
        m_nextCursor ^= 1;
    }
}

void WaveformView::mouseMoveEvent(QMouseEvent *event)
{
    const QPoint pos = eventPos(event);
    const bool snap = !(event->modifiers() & Qt::AltModifier);

    /* Отпускание кнопки досталось не нам (меню, Alt+Tab): без нажатой кнопки перетаскивание кончилось. */
    if ((m_dragging && !(event->buttons() & Qt::LeftButton))
        || (m_dragCursor >= 0 && !(event->buttons() & m_dragCursorButton))
        || (m_rowDrag >= 0 && !(event->buttons() & Qt::LeftButton))) {
        cancelDrags();
    }

    /* Луч держат за имя: окно, курсоры и время под указателем не трогаем. */
    if (m_rowDrag >= 0) {
        if (!m_rowDragActive && qAbs(pos.y() - m_rowDragPressY) > kRowDragPx) {
            m_rowDragActive = true;
            setCursor(Qt::ClosedHandCursor);
        }

        if (m_rowDragActive) {
            moveRowDrag(pos.y());
        }

        return;
    }

    if (m_dragCursor >= 0) {
        /* Окно при слежении едет, и курсор ушёл бы из-под указателя: первое движение слежение выключает. */
        if (pos.x() != m_cursorGrabX) {
            setFollow(false);
        }

        const TimeUs t = xToTime(pos.x());

        m_cursor[m_dragCursor] = snap ? snapToEdge(t) : t;
    }

    if (m_dragging) {
        if (!m_dragMoved && qAbs(pos.x() - m_dragStartX) > 3) {
            /*
             * Сдвиг начинается отсюда, а не с момента нажатия: пока кнопку
             * держали, окно при слежении успело уехать.
             */
            m_dragMoved = true;
            setFollow(false);
            m_dragStartX = pos.x();
            m_dragStartView = m_viewStart;
        }

        if (m_dragMoved) {
            const int dx = pos.x() - m_dragStartX;

            m_viewStart = m_dragStartView
                          - static_cast<TimeUs>(std::llround(static_cast<double>(dx) * static_cast<double>(m_viewSpan)
                                                             / plotRect().width()));
            updateHScroll();
        }
    }

    m_hover = pos.x() >= kNameWidth && pos.x() < width() - m_scroll->width();
    m_hoverX = pos.x();

    if (m_hover) {
        const TimeUs t = xToTime(pos.x());

        m_hoverTime = (m_dragging || m_dragCursor >= 0 || !snap) ? t : snapToEdge(t);
    }

    setResizeCursor(m_dragCursor >= 0 || (!m_dragging && cursorAt(pos) >= 0));
    updateStatus();
    update();
}

void WaveformView::mouseReleaseEvent(QMouseEvent *event)
{
    if (m_rowDrag >= 0 && event->button() == Qt::LeftButton) {
        /* Отпускание без движения - обычный щелчок: луч уже выбран нажатием. */
        if (m_rowDragActive) {
            moveRowDrag(eventPos(event).y());
            finishRowDrag();
        } else {
            cancelRowDrag();
        }

        return;
    }

    if (m_dragCursor >= 0 && event->button() == m_dragCursorButton) {
        m_dragCursor = -1;
        m_dragCursorButton = Qt::NoButton;
        setResizeCursor(cursorAt(eventPos(event)) >= 0);
        return;
    }

    if (event->button() != Qt::LeftButton || !m_dragging) {
        return;
    }

    m_dragging = false;

    if (!m_dragMoved) {
        m_selected = rowAt(eventPos(event).y());
        update();
    }
}

void WaveformView::cancelDrags()
{
    m_dragging = false;
    m_dragMoved = false;
    m_dragCursor = -1;
    m_dragCursorButton = Qt::NoButton;
    cancelRowDrag();
}

int WaveformView::insertionAt(const int y) const
{
    /* Ближайший к указателю промежуток между лучами: верхняя половина луча - перед ним, нижняя - после. */
    int top = rowTop(0);

    for (int i = 0; i < m_traces.size(); i++) {
        const int h = rowHeight(m_traces[i]);

        if (y < top + h / 2) {
            return i;
        }

        top += h;
    }

    return m_traces.size();
}

int WaveformView::insertionY(const int index) const
{
    /* Граница между лучами: верх луча index, а для конца списка - низ последнего. */
    if (index < m_traces.size()) {
        return rowTop(index);
    }

    return m_traces.isEmpty() ? kRuler : rowTop(m_traces.size() - 1) + rowHeight(m_traces.last());
}

void WaveformView::moveRowDrag(const int y)
{
    const QRect plot = plotRect();

    m_rowDragY = y;
    m_rowDropIndex = insertionAt(y);

    /* Указатель у верхнего или нижнего края списка: список едет сам, пока его там держат. */
    const bool nearEdge = (y < plot.top() + kAutoScrollZone && m_scroll->value() > m_scroll->minimum())
                          || (y > plot.bottom() - kAutoScrollZone && m_scroll->value() < m_scroll->maximum());

    if (nearEdge && !m_autoScroll->isActive()) {
        m_autoScroll->start();
    } else if (!nearEdge) {
        m_autoScroll->stop();
    }

    update();
}

void WaveformView::autoScrollRows()
{
    if (!m_rowDragActive) {
        m_autoScroll->stop();
        return;
    }

    const QRect plot = plotRect();
    const int above = plot.top() + kAutoScrollZone - m_rowDragY;
    const int below = m_rowDragY - (plot.bottom() - kAutoScrollZone);

    /* Чем дальше за край зоны, тем быстрее: от пары пикселей до полутора строк за шаг. */
    if (above > 0) {
        m_scroll->setValue(m_scroll->value() - qBound(2, above, 40));
    } else if (below > 0) {
        m_scroll->setValue(m_scroll->value() + qBound(2, below, 40));
    }

    /* Под неподвижным указателем проехали другие лучи: место вставки пересчитываем. */
    moveRowDrag(m_rowDragY);
}

void WaveformView::finishRowDrag()
{
    const int from = m_rowDrag;
    int to = m_rowDropIndex;

    cancelRowDrag();

    if (from < 0 || from >= m_traces.size() || to < 0) {
        return;
    }

    /* Место вставки считалось при луче на старом месте: если он уходит вниз, после изъятия всё сдвигается на одну строку. */
    if (to > from) {
        to--;
    }

    if (to == from) {
        return;
    }

    /* Луч переезжает вместе со своим цветом и видом: цвет закреплён за лучом, а не за строкой. */
    const Trace trace = m_traces[from];

    m_traces.remove(from);
    m_traces.insert(to, trace);
    m_selected = to;
    update();
    emit tracesChanged();
}

void WaveformView::cancelRowDrag()
{
    const bool wasActive = m_rowDragActive;

    m_rowDrag = -1;
    m_rowDragActive = false;
    m_rowDropIndex = -1;
    m_autoScroll->stop();

    if (wasActive) {
        unsetCursor();
        update();
    }
}

void WaveformView::focusOutEvent(QFocusEvent *event)
{
    cancelDrags();
    setResizeCursor(false);
    QWidget::focusOutEvent(event);
}

void WaveformView::leaveEvent(QEvent *)
{
    m_hover = false;
    updateStatus();
    update();
}

void WaveformView::keyPressEvent(QKeyEvent *event)
{
    /* Esc отменяет перестановку: луч остаётся на месте и до отпускания кнопки уже не берётся. */
    if (event->key() == Qt::Key_Escape && m_rowDrag >= 0) {
        cancelRowDrag();
        return;
    }

    if (event->key() == Qt::Key_Delete && m_selected >= 0) {
        removeTrace(m_selected);
        return;
    }

    QWidget::keyPressEvent(event);
}

void WaveformView::showTraceMenu(const int row, const QPoint &globalPos)
{
    QMenu menu(this);
    QMenu *styles = menu.addMenu(QStringLiteral("Вид"));

    const auto addStyle = [&](const QString &text, const TraceStyle style) {
        QAction *action = styles->addAction(text, this, [this, row, style] { setTraceStyle(row, style); });

        action->setCheckable(true);
        action->setChecked(m_traces[row].style == style);
    };

    addStyle(QStringLiteral("Авто"), TraceStyle::Auto);
    addStyle(QStringLiteral("Импульсы"), TraceStyle::Bit);
    addStyle(QStringLiteral("Состояния"), TraceStyle::State);
    addStyle(QStringLiteral("Кривая"), TraceStyle::Analog);

    const auto move = [this](const int from, const int to) {
        if (to < 0 || to >= m_traces.size()) {
            return;
        }

        std::swap(m_traces[from], m_traces[to]);
        m_selected = to;
        update();
        emit tracesChanged();
    };

    QAction *up = menu.addAction(QStringLiteral("Выше"), this, [move, row] { move(row, row - 1); });
    QAction *down = menu.addAction(QStringLiteral("Ниже"), this, [move, row] { move(row, row + 1); });

    up->setEnabled(row > 0);
    down->setEnabled(row < m_traces.size() - 1);

    menu.addSeparator();
    menu.addAction(QStringLiteral("Убрать"), this, [this, row] { removeTrace(row); });
    menu.addAction(QStringLiteral("Убрать все"), this, [this] { clearTraces(); });

    menu.exec(globalPos);
}

void WaveformView::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData()->hasFormat(signalMimeType())) {
        event->acceptProposedAction();
    }
}

void WaveformView::dragMoveEvent(QDragMoveEvent *event)
{
    if (event->mimeData()->hasFormat(signalMimeType())) {
        event->acceptProposedAction();
    }
}

void WaveformView::dropEvent(QDropEvent *event)
{
    if (!event->mimeData()->hasFormat(signalMimeType())) {
        return;
    }

    const QString text = QString::fromUtf8(event->mimeData()->data(signalMimeType()));

    /* Сигналы встают перед лучом, на который их бросили; мимо лучей - в конец. */
    addSignals(text.split(QLatin1Char('\n')), rowAt(eventPos(event).y()));
    event->acceptProposedAction();
}

} // namespace um
