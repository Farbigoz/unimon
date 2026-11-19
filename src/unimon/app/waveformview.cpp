#include "unimon/app/waveformview.h"

#include "unimon/core/timeformat.h"

#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDragEnterEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

namespace um {

namespace {

constexpr int kRuler = 28;
constexpr int kMinNameWidth = 120;  // уже колонку имён не сделать
constexpr int kMinPlotWidth = 150;  // столько остаётся графику при самой широкой колонке
constexpr int kBorderGrip = 3;     // на столько пикселей от границы колонки её можно взять мышью
constexpr int kDefaultNameWidth = 280;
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

/* Строка-заголовок группы: ниже строки луча, чтобы группы не съедали место. */
constexpr int kHeaderHeight = 20;

/* Выделение участка уже стольких пикселей - скорее дрогнувшая рука, чем выбор масштаба. */
constexpr int kMinSelectPx = 5;

/* Флажок закладки на шкале: верхняя половина шкалы, подпись не шире этого. */
constexpr int kFlagHeight = 13;
constexpr int kFlagMaxWidth = 160;

constexpr TimeUs kMinSpan = 100;
constexpr TimeUs kMaxSpan = TimeUs(7) * 24 * 3600 * 1000000;

/* Сколько устройство может молчать, оставаясь "живым": столько же, сколько в DeviceClock до нового сегмента. */
constexpr TimeUs kHoldUs = 3000000;

/* Насколько "сейчас" может обгонять конец приёма живого устройства из-за задержки доставки. */
constexpr TimeUs kEdgeSlackUs = 500000;

/*
 * Цвета лучей. Тёмная тема - как у логического анализатора; у светлой те же
 * оттенки темнее, иначе жёлтое и бирюзовое на белом не читаются. Номер цвета
 * луча общий для обеих тем: при смене темы луч остаётся "своего" цвета.
 */
constexpr int kPaletteSize = 8;

const QColor kDarkPalette[kPaletteSize] = {
    QColor(0x6c, 0xc0, 0x4a), QColor(0x4a, 0xa3, 0xf0), QColor(0xf0, 0xa0, 0x4a), QColor(0xc6, 0x78, 0xdd),
    QColor(0x56, 0xc7, 0xc1), QColor(0xe5, 0xc0, 0x7b), QColor(0xe0, 0x6c, 0x75), QColor(0x9a, 0xa0, 0xa6),
};

const QColor kLightPalette[kPaletteSize] = {
    QColor(0x2e, 0x8b, 0x1f), QColor(0x1f, 0x6f, 0xc4), QColor(0xc0, 0x62, 0x00), QColor(0x93, 0x3d, 0xbf),
    QColor(0x0f, 0x86, 0x80), QColor(0x9a, 0x74, 0x00), QColor(0xc4, 0x34, 0x3e), QColor(0x5f, 0x66, 0x70),
};

/* Цвета состояний хорошо различимы на своём фоне; значение выбирает номер по кругу. */
constexpr int kStatePaletteSize = 10;

const QColor kDarkStatePalette[kStatePaletteSize] = {
    QColor(0x4a, 0xa3, 0xf0), QColor(0x6c, 0xc0, 0x4a), QColor(0xf0, 0xa0, 0x4a), QColor(0xc6, 0x78, 0xdd),
    QColor(0x56, 0xc7, 0xc1), QColor(0xe0, 0x6c, 0x75), QColor(0xf0, 0xe0, 0x4a), QColor(0xe8, 0x7a, 0xc0),
    QColor(0xb8, 0x86, 0x5a), QColor(0x7a, 0x8c, 0xff),
};

const QColor kLightStatePalette[kStatePaletteSize] = {
    QColor(0x1f, 0x6f, 0xc4), QColor(0x2e, 0x8b, 0x1f), QColor(0xc0, 0x62, 0x00), QColor(0x93, 0x3d, 0xbf),
    QColor(0x0f, 0x86, 0x80), QColor(0xc4, 0x34, 0x3e), QColor(0x94, 0x84, 0x00), QColor(0xc0, 0x36, 0x8c),
    QColor(0x86, 0x58, 0x2c), QColor(0x40, 0x52, 0xd6),
};

const QColor kDarkStateZero(0x6e, 0x73, 0x7b);
const QColor kLightStateZero(0x8c, 0x92, 0x9b);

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

/* Русское "смена" при числе n: 1 смена, 2 смены, 5 смен, 21 смена. */
QString changesText(const int n)
{
    const int tens = n % 100;
    const int ones = n % 10;
    const char *word = "смен";

    if (tens < 11 || tens > 14) {
        if (ones == 1) {
            word = "смена";
        } else if (ones >= 2 && ones <= 4) {
            word = "смены";
        }
    }

    return QStringLiteral("%1 %2").arg(n).arg(QString::fromUtf8(word));
}

/* Разность чисел для измерения: всегда со знаком, чтобы было видно направление. */
QString signedNumber(const SignalInfo &signal, const double delta)
{
    /* Ноль без знака: и "-0", и "+0" сбивали бы с толку. */
    if (delta == 0.0) {
        return Registry::formatNumber(signal, 0.0);
    }

    const QString text = Registry::formatNumber(signal, delta);

    return delta > 0.0 ? QLatin1Char('+') + text : text;
}

/* У каких сигналов есть разность значений: у чисел. Бит, перечисление и строка - состояния. */
bool hasDifference(const SignalInfo &signal)
{
    return signal.kind == ValueKind::Unsigned || signal.kind == ValueKind::Signed || signal.kind == ValueKind::Float;
}

/* Мельче шрифт для двух строк измерения в строке луча. */
QFont smallerFont(QFont font)
{
    if (font.pointSizeF() > 0) {
        font.setPointSizeF(font.pointSizeF() * 0.85);
    } else if (font.pixelSize() > 0) {
        font.setPixelSize(qMax(8, font.pixelSize() * 85 / 100));
    }

    return font;
}

} // namespace

/* Цвета одной темы графика. */
struct WaveformView::Colors {
    QColor background;
    QColor panel;
    QColor header;
    QColor selected;
    QColor grid;
    QColor text;
    QColor dim;
    QColor gap;
    QColor restart;
    QColor cursor[2];
    QColor cursorText;
    QColor dropLine;
    QColor hoverLine;
    QColor selection;
    QColor bookmark;
    QColor bookmarkText;
    QColor agentMark; // метки агента
    const QColor *palette;
};

const WaveformView::Colors &WaveformView::colors() const
{
    /* Тёмная тема - прежний вид, светлая - для печати и светлого оформления окна. */
    static const Colors dark = {
        QColor(0x1b, 0x1d, 0x21), QColor(0x23, 0x26, 0x2b), QColor(0x2a, 0x2e, 0x35), QColor(0x2f, 0x3b, 0x52),
        QColor(0x30, 0x34, 0x3b), QColor(0xd0, 0xd3, 0xd8), QColor(0x84, 0x89, 0x92), QColor(0x5a, 0x5e, 0x66),
        QColor(0xe0, 0x6c, 0x75), {QColor(0xff, 0xd2, 0x4a), QColor(0x4a, 0xd2, 0xff)}, QColor(0x1b, 0x1d, 0x21),
        QColor(0xff, 0xff, 0xff), QColor(255, 255, 255, 70), QColor(0x4a, 0xa3, 0xf0, 60), QColor(0xd8, 0x8c, 0xff),
        QColor(0x1b, 0x1d, 0x21), QColor(0x3f, 0xd0, 0xa8), kDarkPalette,
    };
    static const Colors light = {
        QColor(0xfc, 0xfc, 0xfd), QColor(0xee, 0xf0, 0xf3), QColor(0xe1, 0xe5, 0xeb), QColor(0xcc, 0xdb, 0xf3),
        QColor(0xdc, 0xdf, 0xe4), QColor(0x1e, 0x22, 0x28), QColor(0x68, 0x6e, 0x78), QColor(0xa4, 0xa9, 0xb1),
        QColor(0xc4, 0x34, 0x3e), {QColor(0xc2, 0x86, 0x00), QColor(0x00, 0x80, 0xc0)}, QColor(0xff, 0xff, 0xff),
        QColor(0x1e, 0x22, 0x28), QColor(0, 0, 0, 70), QColor(0x1f, 0x6f, 0xc4, 45), QColor(0x93, 0x3d, 0xbf),
        QColor(0xff, 0xff, 0xff), QColor(0x0c, 0x8a, 0x6c), kLightPalette,
    };

    return m_dark ? dark : light;
}

QColor stateValueColor(const qint64 value)
{
    return stateValueColor(value, true);
}

QColor stateValueColor(const qint64 value, const bool dark)
{
    if (value == 0) {
        return dark ? kDarkStateZero : kLightStateZero;
    }

    /* Остаток знаковый и по модулю меньше n: вычитание единицы из самого value переполнилось бы. */
    const qint64 n = kStatePaletteSize;
    const QColor *palette = dark ? kDarkStatePalette : kLightStatePalette;

    return palette[(value % n + n - 1) % n];
}

bool valueMatches(const SignalInfo &signal, const ValueQuery &query, const qint64 value)
{
    switch (signal.kind) {
    case ValueKind::Enum:
        return (query.op == ValueQuery::Op::NotEqual) ? value != query.code : value == query.code;
    case ValueKind::Text: {
        const QString text = signal.texts ? signal.texts->at(value) : QString();

        return text.contains(query.text, Qt::CaseInsensitive);
    }
    case ValueKind::Bool:
    case ValueKind::Unsigned:
    case ValueKind::Signed:
    case ValueKind::Float:
        break;
    }

    const double v = Registry::toNumber(signal, value);

    if (std::isnan(v)) {
        return query.op == ValueQuery::Op::NotEqual;
    }

    /*
     * Равенство - с допуском в последних знаках: число с масштабом (0.1 * 3) не
     * совпадает с набранным "0.3" до бита, а пользователь ищет то, что видит.
     */
    const double tolerance = 1e-9 * qMax(std::fabs(v), std::fabs(query.number)) + 1e-12;
    const bool equal = std::fabs(v - query.number) <= tolerance;

    switch (query.op) {
    case ValueQuery::Op::Equal:
    case ValueQuery::Op::Contains:
        return equal;
    case ValueQuery::Op::NotEqual:
        return !equal;
    case ValueQuery::Op::Less:
        return !equal && v < query.number;
    case ValueQuery::Op::Greater:
        return !equal && v > query.number;
    }

    return false;
}

bool findValueStart(const TraceReader &reader, const SignalInfo &signal, const ValueQuery &query, const TimeUs from,
                    const bool forward, const bool inclusive, TimeUs &found)
{
    const int size = reader.size();

    /* Начало отрезка: условие выполнено здесь и не выполнялось на предыдущем отсчёте той же эпохи. */
    const auto startsAt = [&](const int i) {
        if (!valueMatches(signal, query, reader.valueAt(i))) {
            return false;
        }

        return i == 0 || reader.epochAt(i) != reader.epochAt(i - 1)
               || !valueMatches(signal, query, reader.valueAt(i - 1));
    };

    if (forward) {
        for (int i = reader.lowerBound(inclusive ? from : from + 1); i < size; i++) {
            if (startsAt(i)) {
                found = reader.timeAt(i);
                return true;
            }
        }

        return false;
    }

    for (int i = reader.lowerBound(inclusive ? from + 1 : from) - 1; i >= 0; i--) {
        if (startsAt(i)) {
            found = reader.timeAt(i);
            return true;
        }
    }

    return false;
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

    m_ownMarks = new MarkStore(this);
    m_marks = m_ownMarks;
    connect(m_marks, &MarkStore::changed, this, [this] {
        update();
        emit bookmarksChanged();
    });

    m_scroll = new QScrollBar(Qt::Vertical, this);
    m_scroll->setSingleStep(kRowHeight);
    connect(m_scroll, &QScrollBar::valueChanged, this, [this] { update(); });

    m_hscroll = new QScrollBar(Qt::Horizontal, this);
    m_hscroll->setObjectName(QStringLiteral("timeScroll"));
    m_hscrollHeight = m_hscroll->sizeHint().height();
    connect(m_hscroll, &QScrollBar::valueChanged, this, &WaveformView::onHScroll);
    connect(m_hscroll, &QScrollBar::actionTriggered, this, &WaveformView::onHScrollAction);
    connect(m_hscroll, &QScrollBar::sliderReleased, this, [this] { updateHScroll(); });

    setMinimumSize(kDefaultNameWidth + 200, kRuler + 3 * kRowHeight + m_hscrollHeight);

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
        trace.measureValid = false;
    }

    m_spanCache.clear();
    m_runs.clear();
    invalidateRows();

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
    if (!rowShown(row)) {
        return false;
    }

    const int top = rowTop(row);

    return top + rowHeight(m_traces[row]) > kRuler && top <= plotRect().bottom();
}

int WaveformView::nameWidth() const
{
    return qMax(kMinNameWidth, qMin(m_nameWidth, width() - m_scroll->width() - kMinPlotWidth));
}

void WaveformView::setNameWidth(const int width)
{
    const int bounded = qBound(kMinNameWidth, width, 4000);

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

bool WaveformView::nearNameBorder(const QPoint &pos) const
{
    return qAbs(pos.x() - nameWidth()) <= kBorderGrip;
}

bool WaveformView::isSelected(const int row) const
{
    return row >= 0 && row < m_traces.size() && (row == m_selected || m_selection.contains(m_traces[row].path));
}

void WaveformView::selectOnly(const int row)
{
    m_selected = (row >= 0 && row < m_traces.size()) ? row : -1;
    m_selection.clear();

    if (m_selected >= 0) {
        m_selection.insert(m_traces[m_selected].path);
    }
}

QVector<int> WaveformView::selectedTraces() const
{
    QVector<int> rows;

    for (int row = 0; row < m_traces.size(); row++) {
        if (isSelected(row) && rowShown(row)) {
            rows.append(row);
        }
    }

    return rows;
}

QVector<int> WaveformView::dragRows(const int row) const
{
    QVector<int> rows = isSelected(row) ? selectedTraces() : QVector<int>();

    if (!rows.contains(row)) {
        rows = {row};
    }

    return rows;
}

void WaveformView::removeSelected()
{
    const QVector<int> rows = selectedTraces();

    for (int i = rows.size() - 1; i >= 0; i--) {
        removeTrace(rows[i]);
    }

    selectOnly(m_selected);
    update();
}

void WaveformView::addSignals(const QStringList &paths, int row)
{
    if (row < 0 || row > m_traces.size()) {
        row = m_traces.size();
    }

    bool changed = false;

    /* Луч, вставленный перед лучом группы, попадает в эту группу; вставленный в конец - вне групп. */
    const QString group = (row < m_traces.size()) ? m_traces[row].group : QString();

    for (const QString &path : paths) {
        const bool present = std::any_of(m_traces.cbegin(), m_traces.cend(),
                                         [&path](const Trace &t) { return t.path == path; });

        if (path.isEmpty() || present) {
            continue;
        }

        Trace trace;

        trace.path = path;
        trace.group = group;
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
        normalizeTraces();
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
    m_selection.remove(m_traces[row].path);
    m_traces.remove(row);
    invalidateRows();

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
    invalidateRows();
    selectOnly(-1);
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
        config.group = t.group;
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
        trace.group = config.group.trimmed();
        trace.signal = m_registry->findSignal(config.path);

        if (!trace.group.isEmpty() && !m_userGroups.contains(trace.group)) {
            m_userGroups.append(trace.group);
        }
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
    selectOnly(-1);
    normalizeTraces();
    m_nextColor = nextColor;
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
    invalidateRows();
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
    return QRect(nameWidth(), kRuler, qMax(1, width() - nameWidth() - m_scroll->width()),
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

QString WaveformView::deviceOf(const QString &path)
{
    const int slash = path.indexOf(QLatin1Char('/'));

    return slash < 0 ? path : path.left(slash);
}

QString WaveformView::groupKey(const Trace &trace) const
{
    return m_grouped ? deviceOf(trace.path) : trace.group;
}

void WaveformView::normalizeTraces()
{
    const QString selected = (m_selected >= 0 && m_selected < m_traces.size()) ? m_traces[m_selected].path : QString();

    /* У луча вне групп место -1: такие идут первыми. Сортировка устойчивая - порядок внутри группы прежний. */
    std::stable_sort(m_traces.begin(), m_traces.end(), [this](const Trace &a, const Trace &b) {
        return m_userGroups.indexOf(a.group) < m_userGroups.indexOf(b.group);
    });

    m_selected = -1;

    for (int row = 0; row < m_traces.size() && !selected.isEmpty(); row++) {
        /* Луч, ушедший в свёрнутую группу, выбранным не остаётся: его не видно. */
        if (m_traces[row].path == selected && (m_grouped || !m_collapsed.contains(m_traces[row].group))) {
            m_selected = row;
        }
    }

    invalidateRows();
}

void WaveformView::groupsChanged()
{
    cancelRowDrag();
    normalizeTraces();
    updateScrollBar();
    updateStatus();
    update();
    emit tracesChanged();
}

bool WaveformView::addGroup(const QString &name)
{
    const QString trimmed = name.trimmed();

    if (trimmed.isEmpty() || m_userGroups.contains(trimmed)) {
        return false;
    }

    m_userGroups.append(trimmed);
    m_collapsed.remove(trimmed);
    groupsChanged();

    return true;
}

bool WaveformView::renameGroup(const QString &from, const QString &to)
{
    const QString trimmed = to.trimmed();
    const int index = m_userGroups.indexOf(from);

    if (index < 0 || trimmed.isEmpty() || (trimmed != from && m_userGroups.contains(trimmed))) {
        return false;
    }

    if (trimmed == from) {
        return true;
    }

    m_userGroups[index] = trimmed;

    for (Trace &trace : m_traces) {
        if (trace.group == from) {
            trace.group = trimmed;
        }
    }

    if (m_collapsed.remove(from)) {
        m_collapsed.insert(trimmed);
    }

    groupsChanged();

    return true;
}

void WaveformView::removeGroup(const QString &name, const bool withTraces)
{
    if (!m_userGroups.removeOne(name)) {
        return;
    }

    for (int row = m_traces.size() - 1; row >= 0; row--) {
        if (m_traces[row].group != name) {
            continue;
        }

        if (withTraces) {
            if (row == m_selected) {
                m_selected = -1;
            } else if (row < m_selected) {
                m_selected--;
            }

            m_traces.remove(row);
        } else {
            m_traces[row].group.clear();
        }
    }

    m_collapsed.remove(name);
    groupsChanged();
}

void WaveformView::moveGroup(const QString &name, const int index)
{
    const int from = m_userGroups.indexOf(name);
    const int to = qBound(0, index, m_userGroups.size() - 1);

    if (from < 0 || from == to) {
        return;
    }

    m_userGroups.move(from, to);
    groupsChanged();
}

QString WaveformView::traceGroup(const int row) const
{
    return (row < 0 || row >= m_traces.size()) ? QString() : m_traces[row].group;
}

void WaveformView::setTraceGroup(const int row, const QString &group)
{
    const QString trimmed = group.trimmed();

    if (row < 0 || row >= m_traces.size() || m_traces[row].group == trimmed) {
        return;
    }

    setGroupOfPaths({m_traces[row].path}, trimmed);
}

void WaveformView::setGroupOfPaths(const QStringList &paths, const QString &group)
{
    const QString trimmed = group.trimmed();
    const QString selected = (m_selected >= 0) ? m_traces[m_selected].path : QString();
    QVector<Trace> moved;

    if (!trimmed.isEmpty() && !m_userGroups.contains(trimmed)) {
        m_userGroups.append(trimmed);
    }

    /* Лучи встают в конец новой группы (или в конец лучей вне групп), в прежнем порядке между собой. */
    for (int row = 0; row < m_traces.size();) {
        if (paths.contains(m_traces[row].path) && m_traces[row].group != trimmed) {
            moved.append(m_traces[row]);
            moved.last().group = trimmed;
            m_traces.remove(row);
        } else {
            row++;
        }
    }

    m_traces += moved;
    m_selected = -1;

    for (int row = 0; row < m_traces.size() && !selected.isEmpty(); row++) {
        if (m_traces[row].path == selected) {
            m_selected = row;
        }
    }

    groupsChanged();
}

QVector<GroupConfig> WaveformView::groupConfigs() const
{
    QVector<GroupConfig> configs;

    for (const QString &name : m_userGroups) {
        GroupConfig config;

        config.name = name;
        config.collapsed = m_collapsed.contains(name);
        configs.append(config);
    }

    return configs;
}

void WaveformView::setGroupConfigs(const QVector<GroupConfig> &groups)
{
    for (const QString &name : qAsConst(m_userGroups)) {
        m_collapsed.remove(name);
    }

    m_userGroups.clear();

    for (const GroupConfig &config : groups) {
        const QString name = config.name.trimmed();

        if (name.isEmpty() || m_userGroups.contains(name)) {
            continue;
        }

        m_userGroups.append(name);

        if (config.collapsed) {
            m_collapsed.insert(name);
        }
    }

    for (Trace &trace : m_traces) {
        if (!m_userGroups.contains(trace.group)) {
            trace.group.clear();
        }
    }

    groupsChanged();
}

void WaveformView::invalidateRows()
{
    m_itemsDirty = true;
}

const QVector<WaveformView::RowItem> &WaveformView::rowItems() const
{
    if (!m_itemsDirty) {
        return m_items;
    }

    m_itemsDirty = false;
    m_items.clear();
    m_groupNames.clear();
    m_itemOfTrace.fill(-1, m_traces.size());

    /* Устройство одно на всех: в каждом имени оно повторялось бы, не различая лучей. */
    m_shortNames = m_grouped;

    if (!m_grouped && !m_traces.isEmpty()) {
        const QString device = deviceOf(m_traces.first().path);

        m_shortNames = std::all_of(m_traces.cbegin(), m_traces.cend(),
                                   [&device](const Trace &t) { return deviceOf(t.path) == device; });
    }

    int top = 0;

    const auto addTrace = [&](const int row) {
        RowItem item;

        item.trace = row;
        item.top = top;
        item.height = rowHeight(m_traces[row]);
        top += item.height;
        m_itemOfTrace[row] = m_items.size();
        m_items.append(item);
    };

    QVector<QVector<int>> members;

    if (!m_grouped) {
        /* Свои группы: сверху лучи вне групп, ниже группы в заданном порядке, пустые тоже. */
        m_groupNames = m_userGroups;
        members.resize(m_groupNames.size());

        for (int row = 0; row < m_traces.size(); row++) {
            const int group = m_traces[row].group.isEmpty() ? -1 : m_groupNames.indexOf(m_traces[row].group);

            if (group < 0) {
                addTrace(row);
            } else {
                members[group].append(row);
            }
        }
    } else {
        /* Группы - в порядке первого луча устройства, лучи внутри - в порядке списка: список остаётся прежним. */
        for (int row = 0; row < m_traces.size(); row++) {
            const QString device = deviceOf(m_traces[row].path);
            int group = m_groupNames.indexOf(device);

            if (group < 0) {
                group = m_groupNames.size();
                m_groupNames.append(device);
                members.append(QVector<int>());
            }

            members[group].append(row);
        }
    }

    for (int group = 0; group < m_groupNames.size(); group++) {
        RowItem header;

        header.group = group;
        header.top = top;
        header.height = kHeaderHeight;
        top += header.height;
        m_items.append(header);

        if (!m_collapsed.contains(m_groupNames[group])) {
            for (const int row : members[group]) {
                addTrace(row);
            }
        }
    }

    return m_items;
}

bool WaveformView::shortNames() const
{
    rowItems();

    return m_shortNames;
}

QString WaveformView::displayName(const Trace &trace) const
{
    const int slash = trace.path.indexOf(QLatin1Char('/'));

    return (slash < 0 || !shortNames()) ? trace.path : trace.path.mid(slash + 1);
}

QString WaveformView::traceDisplayName(const int row) const
{
    return (row < 0 || row >= m_traces.size()) ? QString() : displayName(m_traces[row]);
}

bool WaveformView::rowShown(const int row) const
{
    rowItems();

    return row >= 0 && row < m_itemOfTrace.size() && m_itemOfTrace[row] >= 0;
}

int WaveformView::rowTop(const int row) const
{
    const QVector<RowItem> &items = rowItems();
    const int item = (row >= 0 && row < m_itemOfTrace.size()) ? m_itemOfTrace[row] : -1;

    /* Луч свёрнутой группы на экране не стоит: считаем его ниже всего списка, где он не виден. */
    const int top = (item >= 0) ? items[item].top : contentHeight() + height();

    return kRuler - m_scroll->value() + top;
}

int WaveformView::rowAt(const int y) const
{
    if (y < kRuler) {
        return -1;
    }

    const int content = y - kRuler + m_scroll->value();

    for (const RowItem &item : rowItems()) {
        if (content >= item.top && content < item.top + item.height) {
            return item.trace;
        }
    }

    return -1;
}

int WaveformView::headerAt(const int y) const
{
    if (y < kRuler) {
        return -1;
    }

    const int content = y - kRuler + m_scroll->value();

    for (const RowItem &item : rowItems()) {
        if (content >= item.top && content < item.top + item.height) {
            return item.group;
        }
    }

    return -1;
}

int WaveformView::contentHeight() const
{
    const QVector<RowItem> &items = rowItems();

    return items.isEmpty() ? 0 : items.last().top + items.last().height;
}

QRect WaveformView::traceRect(const int row) const
{
    if (!rowShown(row)) {
        return QRect();
    }

    return QRect(0, rowTop(row), width(), rowHeight(m_traces[row]));
}

QRect WaveformView::groupHeaderRect(const QString &device) const
{
    for (const RowItem &item : rowItems()) {
        if (item.group >= 0 && m_groupNames[item.group] == device) {
            return QRect(0, kRuler - m_scroll->value() + item.top, width(), item.height);
        }
    }

    return QRect();
}

void WaveformView::setGrouped(const bool on)
{
    if (m_grouped == on) {
        return;
    }

    /* Строки встают по-другому: взятый за имя луч отпускаем, имена укорачиваем заново. */
    cancelRowDrag();
    m_grouped = on;
    invalidateRows();
    updateScrollBar();
    update();
}

void WaveformView::setGroupCollapsed(const QString &device, const bool collapsed)
{
    if (m_collapsed.contains(device) == collapsed) {
        return;
    }

    cancelRowDrag();

    if (collapsed) {
        m_collapsed.insert(device);

        /* Выбранный луч скрылся: Delete не должен убирать то, чего не видно. */
        if (m_selected >= 0 && groupKey(m_traces[m_selected]) == device) {
            m_selected = -1;
        }
    } else {
        m_collapsed.remove(device);
    }

    invalidateRows();
    updateScrollBar();
    update();
}

void WaveformView::updateScrollBar()
{
    const int page = qMax(1, height() - kRuler - m_hscrollHeight);
    const int w = m_scroll->sizeHint().width();

    m_scroll->setGeometry(width() - w, kRuler, w, page);
    m_scroll->setPageStep(page);
    m_scroll->setRange(0, qMax(0, contentHeight() - page));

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
            trace.measureValid = false;

            /* Вид сигнала стал известен: высота строки могла смениться. */
            invalidateRows();
            updateScrollBar();
            updateStatus();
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

        /* Измерение выбранного луча целиком: в колонке имён оно может не поместиться. */
        if (m_selected >= 0 && m_selected < m_traces.size() && measure(m_traces[m_selected])) {
            const Trace &trace = m_traces[m_selected];

            parts.append(QStringLiteral("%1: %2, %3").arg(displayName(trace), measureLine1(trace), measureLine2(trace)));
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

void WaveformView::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const TimeUs now = m_registry->now();

    if (m_follow) {
        followTo(now);
    }

    m_spanCache.clear();

    /* Вид сигнала (а с ним высота строки) может смениться с новой схемой: строки считаем раз за кадр заново. */
    invalidateRows();

    const QRect plot = plotRect();
    const Colors &c = colors();
    const QVector<Flag> flags = bookmarkFlags();

    p.fillRect(rect(), c.background);
    p.fillRect(0, kRuler, nameWidth(), height() - kRuler, c.panel);

    drawRuler(p, plot, flags);

    if (m_traces.isEmpty()) {
        p.setPen(c.dim);
        p.drawText(plot, Qt::AlignCenter | Qt::TextWordWrap,
                   QStringLiteral("Перетащите сюда сигналы из дерева\nили дважды щёлкните по сигналу"));
    }

    p.save();
    p.setClipRect(0, kRuler, width(), plot.height());

    for (const RowItem &item : rowItems()) {
        const int top = kRuler - m_scroll->value() + item.top;

        if (top + item.height < kRuler || top > height()) {
            continue;
        }

        if (item.trace >= 0) {
            drawRow(p, item.trace, plot, now);
        } else {
            drawHeader(p, item, plot);
        }
    }

    p.restore();

    drawCursors(p, plot, flags);

    p.setPen(c.grid);
    p.drawLine(nameWidth() - 1, 0, nameWidth() - 1, height());
    p.drawLine(0, kRuler - 1, width(), kRuler - 1);

    /* Место, куда встанет перетаскиваемый луч: линия между лучами во всю ширину. */
    if (m_rowDragActive && !m_grouped) {
        /* Рамка вокруг заголовка, на который бросают, или линия там, куда встанет луч. */
        if (m_dropHeader >= 0 && m_dropHeader < m_groupNames.size()) {
            const QRect header = groupHeaderRect(m_groupNames[m_dropHeader]);

            p.setPen(QPen(c.dropLine, 2));
            p.setBrush(Qt::NoBrush);
            p.drawRect(header.adjusted(1, 1, -(width() - plot.right()), -2));
        } else if (m_dropLineY >= 0) {
            const int y = qBound(kRuler, m_dropLineY, plot.bottom());

            p.fillRect(0, y - 1, plot.right() + 1, 3, c.dropLine);
        }
    } else if (m_rowDragActive && m_rowDropIndex >= 0) {
        const int y = qBound(kRuler, insertionY(m_rowDropIndex), plot.bottom());

        p.fillRect(0, y - 1, plot.right() + 1, 3, c.dropLine);
    }

    /* Выделяемый участок: полупрозрачная полоса во всю высоту графика. */
    if (m_selecting) {
        const int x0 = qBound(plot.left(), qMin(m_selectFromX, m_selectToX), plot.right());
        const int x1 = qBound(plot.left(), qMax(m_selectFromX, m_selectToX), plot.right());
        QColor border = c.selection;

        border.setAlpha(200);
        p.fillRect(QRect(x0, kRuler, x1 - x0 + 1, plot.height()), c.selection);
        p.setPen(border);
        p.drawLine(x0, kRuler, x0, plot.bottom());
        p.drawLine(x1, kRuler, x1, plot.bottom());
    }

    /* Начало захвата по часам ПК может появиться само: цена деления реального времени тогда другая. */
    updateScale();
}

void WaveformView::drawRuler(QPainter &p, const QRect &plot, const QVector<Flag> &flags)
{
    const Colors &c = colors();

    p.fillRect(0, 0, width(), kRuler, c.panel);

    const QString unit = wallActive() ? QStringLiteral("чч:мм:сс") : QStringLiteral("с");
    const QString title = QStringLiteral("%1, %2").arg(
        m_mode == TimeMode::Device ? QStringLiteral("время устройств") : QStringLiteral("время ПК"), unit);

    p.setPen(c.dim);

    if (m_wallClock && !wallActive()) {
        /* Реальное время выбрано, но начала захвата по часам ПК нет: шкала от начала, и это сказано прямо. */
        p.drawText(QRect(8, 1, nameWidth() - 16, 13), Qt::AlignVCenter | Qt::AlignLeft, title);
        p.setPen(c.restart);
        p.drawText(QRect(8, 14, nameWidth() - 16, 13), Qt::AlignVCenter | Qt::AlignLeft,
                   QStringLiteral("реальное время неизвестно"));
    } else {
        p.drawText(QRect(8, 0, nameWidth() - 16, kRuler), Qt::AlignVCenter | Qt::AlignLeft, title);
    }

    const RulerScale scale = rulerScale();

    if (!scale.valid) {
        return;
    }

    const TimeUs end = m_viewStart + m_viewSpan;
    const QFontMetrics fm(p.font());

    p.save();
    p.setClipRect(plot.left(), 0, plot.width(), height());

    /* Деления считаются во "времени подписи" u = t + offset: в реальном времени они стоят на круглых часах и минутах. */
    for (TimeUs u = floorTo(m_viewStart + scale.offset, scale.ticks.minorStep); u - scale.offset <= end;
         u += scale.ticks.minorStep) {
        const int x = static_cast<int>(std::lround(timeToX(u - scale.offset)));
        const bool major = (floorTo(u, scale.ticks.majorStep) == u);

        if (major) {
            const QString label = tickLabel(u, scale.ticks.majorStep);

            p.setPen(c.grid);
            p.drawLine(x, kRuler, x, plot.bottom());
            p.setPen(c.dim);
            p.drawLine(x, kRuler - 10, x, kRuler - 1);

            /* Подпись, на которую лёг флажок закладки, не пишем: две надписи друг на друге не читаются. */
            const QRect labelRect(x + 4, kRuler - 10 - fm.ascent(), fm.horizontalAdvance(label), fm.height());
            const bool covered = std::any_of(flags.cbegin(), flags.cend(),
                                             [&labelRect](const Flag &f) { return f.plate.intersects(labelRect); });

            if (!covered) {
                p.setPen(c.text);
                p.drawText(x + 4, kRuler - 10, label);
            }
        } else {
            p.setPen(c.dim);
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

QString WaveformView::hoverValueText()
{
    if (!m_hover || m_dragging || m_selecting || m_dragCursor >= 0 || m_rowDrag >= 0 || m_hoverY < kRuler) {
        return QString();
    }

    const int row = rowAt(m_hoverY);

    if (row < 0 || m_traces[row].signal < 0) {
        return QString();
    }

    const SignalInfo &s = m_registry->signal(m_traces[row].signal);
    const int deviceId = m_registry->group(s.group).device;
    const TraceReader reader(s.series, m_registry->device(deviceId).clock, m_mode);
    qint64 value = 0;

    if (!valueAtTime(reader, spansFor(deviceId, m_registry->now()), m_hoverTime, value)) {
        return QString();
    }

    return QStringLiteral("%1: %2").arg(m_traces[row].path.section(QLatin1Char('/'), -1),
                                        Registry::formatValue(s, value));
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
    const Colors &c = colors();
    const QColor color = lineColor(trace);
    QString valueText;
    QString scaleText;

    if (isSelected(row)) {
        p.fillRect(0, top, nameWidth(), h, c.selected);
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
                p.fillRect(QRectF(x0, top + 1, x1 - x0, h - 1), QBrush(c.gap, Qt::BDiagPattern));
            }

            if (spans[k].epoch != spans[k - 1].epoch) {
                p.setPen(QPen(c.restart, 1, Qt::DashLine));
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

    /*
     * Стоят оба курсора - вместо значения измерение, двумя строками мельче: значения
     * в X1 и X2, ниже разность и число смен. В строку луча обычной высоты две строки
     * обычного шрифта не помещаются, а одна выходила шире половины колонки имён.
     */
    QString line1;
    QString line2;
    int valueWidth = 0;
    const bool measuring = measure(trace);

    /* Шрифт измерения нужен только при двух курсорах: без них кадр за него не платит. */
    const QFont small = measuring ? smallerFont(p.font()) : QFont();
    const QFontMetrics sfm = measuring ? QFontMetrics(small) : fm;

    if (measuring) {
        line1 = measureLine1(trace);
        line2 = measureLine2(trace);
        valueWidth = qMin(qMax(sfm.horizontalAdvance(line1), sfm.horizontalAdvance(line2)), nameWidth() * 3 / 5);
    } else {
        valueWidth = qMin(fm.horizontalAdvance(valueText), nameWidth() / 2);
    }

    const QRect nameRect(8, top, nameWidth() - 24 - valueWidth, kRowHeight);
    const QRect valueRect(nameWidth() - 8 - valueWidth, top, valueWidth, kRowHeight);
    const bool shortName = shortNames();

    /* Имя меняется редко, а укорачивание - та же раскладка текста: пересчитываем, только если сменилась ширина или вид. */
    if (trace.elidedWidth != nameRect.width() || trace.elidedShort != shortName) {
        trace.elidedWidth = nameRect.width();
        trace.elidedShort = shortName;
        trace.elidedName = fm.elidedText(displayName(trace), Qt::ElideLeft, nameRect.width());
    }

    p.setPen(trace.signal >= 0 ? color : c.dim);
    drawTextLine(p, fm, nameRect, trace.elidedName);

    p.setPen(trace.signal >= 0 ? c.text : c.dim);

    /* Текст справа по краю; не поместился - обрезан с конца. */
    const auto drawRight = [&p](const QFontMetrics &metrics, const QRect &box, const QString &text) {
        const int advance = metrics.horizontalAdvance(text);

        if (advance <= box.width()) {
            drawTextLine(p, metrics, box, text, advance);
        } else {
            const QString elided = metrics.elidedText(text, Qt::ElideRight, box.width());

            drawTextLine(p, metrics, box, elided, metrics.horizontalAdvance(elided));
        }
    };

    if (measuring) {
        const int half = kRowHeight / 2;

        p.save();
        p.setFont(small);
        drawRight(sfm, QRect(valueRect.left(), top + 1, valueWidth, half - 1), line1);
        p.setPen(c.dim);
        drawRight(sfm, QRect(valueRect.left(), top + half - 1, valueWidth, half), line2);
        p.restore();
    } else {
        drawRight(fm, valueRect, valueText);
    }

    if (!scaleText.isEmpty()) {
        p.setPen(c.dim);
        p.drawText(8, top + kRowHeight - 4 + fm.ascent(), fm.elidedText(scaleText, Qt::ElideRight, nameWidth() - 16));
    }

    p.setPen(c.grid);
    p.drawLine(0, top + h - 1, width(), top + h - 1);
}

void WaveformView::drawHeader(QPainter &p, const RowItem &item, const QRect &plot)
{
    const Colors &c = colors();
    const int top = kRuler - m_scroll->value() + item.top;
    const QString &device = m_groupNames[item.group];
    const bool collapsed = m_collapsed.contains(device);
    const QFontMetrics fm(p.font());
    int count = 0;

    for (const Trace &trace : m_traces) {
        if (groupKey(trace) == device) {
            count++;
        }
    }

    /* Заголовок во всю ширину: группа видна и там, где имена уже прокручены. */
    p.fillRect(0, top, plot.right() + 1, item.height, c.header);

    /* Треугольник: вниз - группа раскрыта, вправо - свёрнута. */
    QPolygonF arrow;
    const double cx = 13.5;
    const double cy = top + item.height / 2.0;

    if (collapsed) {
        arrow << QPointF(cx - 2.5, cy - 4.5) << QPointF(cx + 2.5, cy) << QPointF(cx - 2.5, cy + 4.5);
    } else {
        arrow << QPointF(cx - 4.5, cy - 2.5) << QPointF(cx + 4.5, cy - 2.5) << QPointF(cx, cy + 2.5);
    }

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(c.dim);
    p.drawPolygon(arrow);
    p.restore();

    QFont bold = p.font();

    bold.setBold(true);
    p.save();
    p.setFont(bold);
    p.setPen(c.text);

    const QFontMetrics bfm(bold);
    const QRect nameRect(24, top, nameWidth() - 32, item.height);
    const QString name = bfm.elidedText(device, Qt::ElideRight, nameRect.width() - fm.horizontalAdvance(QStringLiteral(" (999)")));

    drawTextLine(p, bfm, nameRect, name);
    p.restore();

    p.setPen(c.dim);
    drawTextLine(p, fm, QRect(24 + bfm.horizontalAdvance(name) + 6, top, 60, item.height),
                 QStringLiteral("(%1)").arg(count));

    p.setPen(c.grid);
    p.drawLine(0, top + item.height - 1, width(), top + item.height - 1);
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
    const QColor textColor = colors().text;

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

        const QColor boxColor = byValue ? stateValueColor(stateColorKey(signal, run.first), m_dark) : color;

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

            p.setPen(textColor);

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

void WaveformView::drawCursors(QPainter &p, const QRect &plot, const QVector<Flag> &flags)
{
    const Colors &c = colors();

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

            p.setPen(c.restart);
            p.drawLine(x, 2, x, kRuler - 1);
            p.drawText(x + 4, 12, QStringLiteral("⟳ %1").arg(m_registry->device(it.key()).name));
        }
    }

    /*
     * Метки: тонкая линия через весь график и флажок с номером и описанием в верхней
     * половине шкалы. У интервала - две линии, полупрозрачная полоса между ними и
     * скоба под флажком. Метки агента - своим цветом. На луче, где метка
     * поставлена, у её начала - треугольник.
     */
    if (!flags.isEmpty()) {
        const QFontMetrics fm(p.font());

        for (const Flag &flag : flags) {
            const QColor base = flag.agent ? c.agentMark : c.bookmark;
            QColor line = base;
            QColor band = base;

            line.setAlpha(150);
            band.setAlpha(26);

            if (flag.interval) {
                p.fillRect(QRect(QPoint(flag.x, kRuler), QPoint(flag.x2, plot.bottom())), band);
                p.setPen(QPen(base, 2));
                p.drawLine(flag.x, kFlagHeight + 3, flag.x2, kFlagHeight + 3);
            }

            p.setPen(QPen(line, 1, Qt::DashLine));

            if (flag.startShown) {
                p.drawLine(flag.x, flag.plate.bottom() + 1, flag.x, plot.bottom());
            }

            if (flag.interval && flag.endShown) {
                p.drawLine(flag.x2, kFlagHeight + 3, flag.x2, plot.bottom());
            }

            p.fillRect(flag.plate, base);

            if (!flag.text.isEmpty()) {
                p.setPen(c.bookmarkText);
                drawTextLine(p, fm, flag.plate.adjusted(3, 0, 0, 0), flag.text);
            }

            if (flag.startShown && !flag.signal.isEmpty()) {
                for (int row = 0; row < m_traces.size(); row++) {
                    if (m_traces[row].path != flag.signal || !rowVisible(row)) {
                        continue;
                    }

                    const int top = qMax(rowTop(row), kRuler);
                    QPolygonF pointer;

                    pointer << QPointF(flag.x - 5, top) << QPointF(flag.x + 5, top) << QPointF(flag.x, top + 7);
                    p.save();
                    p.setRenderHint(QPainter::Antialiasing, true);
                    p.setPen(Qt::NoPen);
                    p.setBrush(base);
                    p.drawPolygon(pointer);
                    p.restore();
                }
            }
        }
    }

    if (m_hover && inView(m_hoverTime)) {
        const int x = static_cast<int>(std::lround(timeToX(m_hoverTime)));

        p.setPen(c.hoverLine);
        p.drawLine(x, kRuler, x, plot.bottom());
    }

    for (int i = 0; i < 2; i++) {
        if (!m_cursorSet[i] || !inView(m_cursor[i])) {
            continue;
        }

        const int x = static_cast<int>(std::lround(timeToX(m_cursor[i])));
        const QRect label(x + 1, kRuler - 14, 20, 13);

        p.setPen(c.cursor[i]);
        p.drawLine(x, kRuler - 14, x, plot.bottom());
        p.fillRect(label, c.cursor[i]);
        p.setPen(c.cursorText);
        p.drawText(label, Qt::AlignCenter, QStringLiteral("X%1").arg(i + 1));
    }

    /*
     * Плашка со значением под указателем. Рисуется самим графиком, а не системной подсказкой:
     * та появляется с задержкой и мигает при движении. У края окна плашка уходит на другую сторону.
     */
    const QString hoverText = hoverValueText();

    if (!hoverText.isEmpty()) {
        const QFontMetrics fm(p.font());
        const QSize size(fm.horizontalAdvance(hoverText) + 12, fm.height() + 6);
        int x = m_hoverX + 14;
        int y = m_hoverY + 18;

        if (x + size.width() > plot.right()) {
            x = m_hoverX - 10 - size.width();
        }

        if (y + size.height() > plot.bottom()) {
            y = m_hoverY - 8 - size.height();
        }

        const QRect plate(QPoint(qMax(x, plot.left()), qMax(y, kRuler)), size);

        p.setPen(c.dim);
        p.setBrush(c.header);
        p.drawRect(plate.adjusted(0, 0, -1, -1));
        p.setPen(c.text);
        p.drawText(plate, Qt::AlignCenter, hoverText);
    }

    p.restore();
}

QVector<WaveformView::Flag> WaveformView::bookmarkFlags() const
{
    QVector<Flag> flags;
    const QVector<Mark> &marks = m_marks->marks();

    if (marks.isEmpty()) {
        return flags;
    }

    const QRect plot = plotRect();
    const TimeUs viewEnd = m_viewStart + m_viewSpan;
    const QFontMetrics fm(font());

    for (int i = 0; i < marks.size(); i++) {
        const Mark &mark = marks[i];

        if (!mark.visible || mark.end < m_viewStart || mark.start > viewEnd) {
            continue;
        }

        Flag flag;

        flag.index = i;
        flag.id = mark.id;
        flag.interval = mark.interval;
        flag.agent = (mark.author == MarkAuthor::Agent);
        flag.signal = mark.signal;
        flag.startShown = (mark.start >= m_viewStart);
        flag.endShown = (mark.end <= viewEnd);
        flag.x = flag.startShown ? static_cast<int>(std::lround(timeToX(mark.start))) : plot.left();
        flag.x2 = flag.endShown ? static_cast<int>(std::lround(timeToX(mark.end))) : plot.right();

        /* На флажке номер метки, описание и, у интервала, длительность. */
        flag.text = QString::number(mark.id);

        if (!mark.text.isEmpty()) {
            flag.text += QLatin1Char(' ') + mark.text;
        }

        if (mark.interval) {
            flag.text += QStringLiteral(" · ") + formatDuration(mark.duration());
        }

        flags.append(flag);
    }

    /* Метки идут по времени начала, но у интервалов, начатых левее окна, флажок прижат к краю: порядок по экрану. */
    std::stable_sort(flags.begin(), flags.end(), [](const Flag &a, const Flag &b) { return a.x < b.x; });

    /*
     * Флажок не шире промежутка до следующего: подписи соседних меток не ложатся
     * друг на друга, длинная укорачивается (номер остаётся, пока есть место).
     */
    for (int k = 0; k < flags.size(); k++) {
        Flag &flag = flags[k];
        const int room = ((k + 1 < flags.size()) ? flags[k + 1].x : plot.right() + 1) - flag.x - 2;
        const int available = qMin(kFlagMaxWidth, room) - 6;
        int width = 8;

        flag.text = (available >= fm.horizontalAdvance(QStringLiteral("…")) * 2)
                        ? fm.elidedText(flag.text, Qt::ElideRight, available)
                        : QString();
        width = flag.text.isEmpty() ? 8 : fm.horizontalAdvance(flag.text) + 6;
        flag.plate = QRect(flag.x, 1, qMax(3, qMin(width, room)), kFlagHeight);
    }

    return flags;
}

int WaveformView::flagAt(const QPoint &pos) const
{
    for (const Flag &flag : bookmarkFlags()) {
        /* Флажок и древко на шкале: в узкий флажок без подписи попасть иначе трудно. */
        if (flag.plate.adjusted(-3, 0, 0, 0).contains(pos)
            || (qAbs(pos.x() - flag.x) <= 3 && pos.y() >= 0 && pos.y() < kRuler)) {
            return flag.index;
        }
    }

    return -1;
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

    if (pos.x() < nameWidth()) {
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

    /* Подсказка относилась к прошлому действию. */
    if (!m_hint.isEmpty()) {
        setHint(QString());
    }

    /* Граница между именами и графиком: за неё колонку имён делают шире или уже. */
    if (event->button() == Qt::LeftButton && nearNameBorder(pos)) {
        cancelDrags();
        m_resizeNames = true;
        setCursor(Qt::SplitHCursor);
        return;
    }

    if (pos.x() < nameWidth()) {
        const int header = (row < 0) ? headerAt(pos.y()) : -1;

        /* Щелчок по заголовку группы сворачивает или разворачивает её. */
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const QPoint globalPos = event->globalPosition().toPoint();
#else
        const QPoint globalPos = event->globalPos();
#endif

        if (header >= 0) {
            if (event->button() == Qt::LeftButton) {
                const QString device = m_groupNames[header];

                setGroupCollapsed(device, !m_collapsed.contains(device));
            } else if (event->button() == Qt::RightButton && !m_grouped) {
                cancelDrags();
                showGroupMenu(header, globalPos);
            }

            return;
        }

        const Qt::KeyboardModifiers mods = event->modifiers();
        const bool left = (event->button() == Qt::LeftButton);

        m_collapseOnRelease = false;

        if (row < 0) {
            selectOnly(-1);
        } else if (left && (mods & Qt::ShiftModifier) && m_selected >= 0) {
            /* Shift: все лучи на экране от выбранного до этого; выбранный остаётся точкой отсчёта. */
            QVector<int> shown;

            for (const RowItem &item : rowItems()) {
                if (item.trace >= 0) {
                    shown.append(item.trace);
                }
            }

            const int a = shown.indexOf(m_selected);
            const int b = shown.indexOf(row);

            if (a < 0 || b < 0) {
                selectOnly(row);
            } else {
                m_selection.clear();

                for (int i = qMin(a, b); i <= qMax(a, b); i++) {
                    m_selection.insert(m_traces[shown[i]].path);
                }
            }
        } else if (left && (mods & Qt::ControlModifier)) {
            /* Ctrl: луч добавляется к выбранным или уходит из них. */
            const QString path = m_traces[row].path;

            if (isSelected(row)) {
                m_selection.remove(path);

                if (m_selected == row) {
                    m_selected = -1;

                    const QVector<int> rest = selectedTraces();

                    m_selected = rest.isEmpty() ? -1 : rest.first();
                }
            } else {
                if (m_selected >= 0) {
                    m_selection.insert(m_traces[m_selected].path);
                }

                m_selection.insert(path);
                m_selected = row;
            }
        } else if (isSelected(row) && selectedTraces().size() > 1) {
            /* Нажали на один из нескольких выбранных: их можно тащить вместе. Остальные снимутся, если это был щелчок. */
            m_selected = row;
            m_collapseOnRelease = left;
        } else {
            selectOnly(row);
        }

        updateStatus();
        update();

        /* Правая кнопка по пустому месту колонки имён: здесь заводят группу. */
        if (event->button() == Qt::RightButton && row < 0 && pos.y() >= kRuler && !m_grouped) {
            QMenu menu(this);

            cancelDrags();
            menu.addAction(QStringLiteral("Новая группа…"), this, [this] { promptNewGroup({}); });
            menu.exec(globalPos);
            return;
        }

        /* Нажатие только выбирает луч; взят он будет, когда указатель уйдёт по вертикали. С Ctrl и Shift - только выбор. */
        if (left && row >= 0 && !(mods & (Qt::ControlModifier | Qt::ShiftModifier))) {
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
        /* Правая кнопка по флажку метки - меню метки, а не курсор. */
        const int flag = (event->button() == Qt::RightButton) ? flagAt(pos) : -1;

        /* Левая кнопка по самому флажку выбирает метку в списке меток; курсор при этом ставится как обычно. */
        if (event->button() == Qt::LeftButton) {
            for (const Flag &f : bookmarkFlags()) {
                if (f.plate.contains(pos)) {
                    emit markActivated(f.id);
                    break;
                }
            }
        }

        if (flag >= 0) {
            cancelDrags();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            showBookmarkMenu(flag, event->globalPosition().toPoint());
#else
            showBookmarkMenu(flag, event->globalPos());
#endif
            return;
        }

        /* Правее графика шкала над вертикальной полосой: курсор там не было бы видно. */
        if ((event->button() == Qt::LeftButton || event->button() == Qt::RightButton) && pos.x() <= plotRect().right()) {
            const int index = (event->button() == Qt::LeftButton) ? 0 : 1;

            /* Второе нажатие двойного щелчка ставит закладку и возвращает X1 туда, где он был до первого. */
            if (index == 0) {
                m_rulerPressSet = m_cursorSet[0];
                m_rulerPressCursor = m_cursor[0];
            }

            placeCursor(index, pos.x(), snap);
            m_dragCursor = index;
            m_dragCursorButton = event->button();
            m_cursorGrabX = pos.x();
            m_nextCursor = index ^ 1;
            setResizeCursor(true);
        }

        return;
    }

    /* Shift + левая кнопка: выделение участка по времени, отпускание покажет его во всё окно. */
    if (event->button() == Qt::LeftButton && (event->modifiers() & Qt::ShiftModifier) && pos.x() <= plotRect().right()) {
        m_selecting = true;
        m_selectFromX = pos.x();
        m_selectToX = pos.x();
        update();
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
    } else if (event->button() == Qt::MiddleButton) {
        /* Средняя кнопка ставит курсоры по очереди: X1, X2, снова X1. */
        placeCursor(m_nextCursor, pos.x(), snap);
        m_nextCursor ^= 1;
    } else if (event->button() == Qt::RightButton && pos.x() <= plotRect().right()) {
        cancelDrags();

        QMenu *menu = createPlotMenu(pos, snap);

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        menu->exec(event->globalPosition().toPoint());
#else
        menu->exec(event->globalPos());
#endif
        delete menu;
    }
}

void WaveformView::mouseMoveEvent(QMouseEvent *event)
{
    const QPoint pos = eventPos(event);
    const bool snap = !(event->modifiers() & Qt::AltModifier);

    /* Отпускание кнопки досталось не нам (меню, Alt+Tab): без нажатой кнопки перетаскивание кончилось. */
    if ((m_dragging && !(event->buttons() & Qt::LeftButton))
        || (m_dragCursor >= 0 && !(event->buttons() & m_dragCursorButton))
        || (m_rowDrag >= 0 && !(event->buttons() & Qt::LeftButton))
        || (m_resizeNames && !(event->buttons() & Qt::LeftButton))
        || (m_selecting && !(event->buttons() & Qt::LeftButton))) {
        cancelDrags();
    }

    if (m_resizeNames) {
        setNameWidth(pos.x());
        return;
    }

    if (m_selecting) {
        m_selectToX = pos.x();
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

    m_hover = pos.x() >= nameWidth() && pos.x() < width() - m_scroll->width();
    m_hoverX = pos.x();
    m_hoverY = pos.y();

    if (m_hover) {
        const TimeUs t = xToTime(pos.x());

        m_hoverTime = (m_dragging || m_dragCursor >= 0 || !snap) ? t : snapToEdge(t);
    }

    /* У границы колонки имён указатель показывает, что её можно тянуть. */
    if (!m_dragging && !m_selecting && m_dragCursor < 0 && m_rowDrag < 0 && nearNameBorder(pos)) {
        if (QWidget::cursor().shape() != Qt::SplitHCursor) {
            setCursor(Qt::SplitHCursor);
        }
    } else if (m_rowDrag < 0) {
        setResizeCursor(m_dragCursor >= 0 || (!m_dragging && !m_selecting && cursorAt(pos) >= 0));
    }
    updateStatus();
    update();
}

void WaveformView::mouseReleaseEvent(QMouseEvent *event)
{
    if (m_selecting && event->button() == Qt::LeftButton) {
        finishSelection(eventPos(event).x());
        return;
    }

    if (m_resizeNames && event->button() == Qt::LeftButton) {
        m_resizeNames = false;

        if (!nearNameBorder(eventPos(event))) {
            unsetCursor();
        }

        return;
    }

    if (m_rowDrag >= 0 && event->button() == Qt::LeftButton) {
        /* Отпускание без движения - обычный щелчок: луч уже выбран нажатием. */
        if (m_rowDragActive) {
            moveRowDrag(eventPos(event).y());
            finishRowDrag();
        } else {
            /* Щёлкнули по одному из нескольких выбранных и никуда не повели: выбранным остаётся он один. */
            if (m_collapseOnRelease) {
                selectOnly(m_rowDrag);
                updateStatus();
                update();
            }

            cancelRowDrag();
        }

        m_collapseOnRelease = false;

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
        selectOnly(rowAt(eventPos(event).y()));
        update();
    }
}

void WaveformView::cancelDrags()
{
    if (m_selecting) {
        m_selecting = false;
        update();
    }

    m_dragging = false;
    m_dragMoved = false;
    m_dragCursor = -1;
    m_dragCursorButton = Qt::NoButton;

    if (m_resizeNames) {
        m_resizeNames = false;
        unsetCursor();
    }

    cancelRowDrag();
}

QVector<int> WaveformView::dragCandidates() const
{
    QVector<int> rows;

    /* Лучи сверху вниз, как на экране; при группировке - только из группы взятого луча, свёрнутых там нет. */
    const QString device = (m_grouped && m_rowDrag >= 0 && m_rowDrag < m_traces.size())
                               ? deviceOf(m_traces[m_rowDrag].path)
                               : QString();

    for (const RowItem &item : rowItems()) {
        if (item.trace >= 0 && (!m_grouped || deviceOf(m_traces[item.trace].path) == device)) {
            rows.append(item.trace);
        }
    }

    return rows;
}

int WaveformView::insertionAt(const int y) const
{
    /* Ближайший к указателю промежуток между лучами: верхняя половина луча - перед ним, нижняя - после. */
    const QVector<int> rows = dragCandidates();

    for (int i = 0; i < rows.size(); i++) {
        if (y < rowTop(rows[i]) + rowHeight(m_traces[rows[i]]) / 2) {
            return i;
        }
    }

    return rows.size();
}

int WaveformView::insertionY(const int index) const
{
    /* Граница между лучами: верх луча index, а для конца списка - низ последнего. */
    const QVector<int> rows = dragCandidates();

    if (index < rows.size()) {
        return rowTop(rows[index]);
    }

    return rows.isEmpty() ? kRuler : rowTop(rows.last()) + rowHeight(m_traces[rows.last()]);
}

void WaveformView::moveRowDrag(const int y)
{
    const QRect plot = plotRect();

    m_rowDragY = y;
    m_rowDropIndex = insertionAt(y);
    m_dropHeader = -1;
    m_dropRef = -1;
    m_dropUngroup = false;
    m_dropLineY = -1;

    if (!m_grouped) {
        const QVector<RowItem> &items = rowItems();
        const int header = headerAt(y);
        const int row = rowAt(y);
        const int bottom = kRuler - m_scroll->value() + contentHeight();

        if (header >= 0) {
            m_dropHeader = header;
        } else if (row >= 0) {
            const int top = rowTop(row);
            const int h = rowHeight(m_traces[row]);

            m_dropRef = row;
            m_dropAfter = (y >= top + h / 2);
            m_dropLineY = m_dropAfter ? top + h : top;
        } else if (y >= bottom) {
            m_dropUngroup = true;
            m_dropLineY = bottom;
        } else if (!items.isEmpty() && items.first().trace >= 0 && y < rowTop(items.first().trace)) {
            /* Выше первого луча (над шкалой): в самое начало списка. */
            m_dropRef = items.first().trace;
            m_dropAfter = false;
            m_dropLineY = rowTop(m_dropRef);
        }
    }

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

void WaveformView::finishGroupDrop()
{
    const int dragged = m_rowDrag;
    const int header = m_dropHeader;
    const int ref = m_dropRef;
    const bool after = m_dropAfter;
    const bool ungroup = m_dropUngroup;

    /* Едут все выбранные лучи, если взят один из них; между собой они остаются в прежнем порядке. */
    const QVector<int> rows = (dragged >= 0 && dragged < m_traces.size()) ? dragRows(dragged) : QVector<int>();

    cancelRowDrag();

    if (rows.isEmpty()) {
        return;
    }

    QString group;
    QString refPath;

    if (header >= 0 && header < m_userGroups.size()) {
        group = m_userGroups[header];
    } else if (ungroup) {
        group.clear();
    } else if (ref >= 0 && ref < m_traces.size() && !rows.contains(ref)) {
        group = m_traces[ref].group;
        refPath = m_traces[ref].path;
    } else {
        return;
    }

    const QVector<TraceConfig> before = traceConfigs();
    const QString pressed = m_traces[dragged].path;
    QVector<Trace> moved;

    for (int i = rows.size() - 1; i >= 0; i--) {
        moved.prepend(m_traces[rows[i]]);
        moved.first().group = group;
        m_traces.remove(rows[i]);
    }

    int insert = m_traces.size();

    for (int row = 0; row < m_traces.size() && !refPath.isEmpty(); row++) {
        if (m_traces[row].path == refPath) {
            insert = after ? row + 1 : row;
        }
    }

    for (int i = 0; i < moved.size(); i++) {
        m_traces.insert(insert + i, moved[i]);

        if (moved[i].path == pressed) {
            m_selected = insert + i;
        }
    }

    /* Свёрнутая группа принимает лучи, не раскрываясь: выбранными они тогда не остаются (см. normalizeTraces). */
    normalizeTraces();
    updateScrollBar();
    updateStatus();
    update();

    /* Бросили туда же, где лучи стояли: ничего не изменилось. */
    if (!(traceConfigs() == before)) {
        emit tracesChanged();
    }
}

void WaveformView::finishRowDrag()
{
    if (!m_grouped) {
        finishGroupDrop();
        return;
    }

    const QVector<int> rows = dragCandidates();
    const int dragged = m_rowDrag;
    const int from = rows.indexOf(dragged);
    int to = m_rowDropIndex;

    cancelRowDrag();

    if (dragged < 0 || dragged >= m_traces.size() || from < 0 || to < 0) {
        return;
    }

    /* Место вставки считалось при луче на старом месте: если он уходит вниз, после изъятия всё сдвигается на одну строку. */
    if (to > from) {
        to--;
    }

    if (to == from) {
        return;
    }

    /*
     * Место - среди строк на экране. Лучи переставляются только по местам в списке,
     * которые заняты кандидатами: при группировке это места лучей той же группы, и
     * лучи других устройств, а с ними и порядок групп (по первому лучу устройства),
     * остаются как были. Без группировки места - весь список, это обычный перенос.
     * Луч переезжает вместе со своим цветом и видом: цвет закреплён за лучом, а не за строкой.
     */
    QVector<int> order = rows;

    order.remove(from);
    order.insert(to, dragged);

    const QVector<Trace> before = m_traces;

    for (int k = 0; k < rows.size(); k++) {
        m_traces[rows[k]] = before[order[k]];
    }

    m_selected = rows[to];
    invalidateRows();
    updateStatus();
    update();
    emit tracesChanged();
}

void WaveformView::cancelRowDrag()
{
    const bool wasActive = m_rowDragActive;

    m_rowDrag = -1;
    m_rowDragActive = false;
    m_rowDropIndex = -1;
    m_dropHeader = -1;
    m_dropRef = -1;
    m_dropUngroup = false;
    m_dropLineY = -1;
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

    /* Esc отменяет и выделение участка: окно остаётся прежним. */
    if (event->key() == Qt::Key_Escape && m_selecting) {
        m_selecting = false;
        update();
        return;
    }

    if (event->key() == Qt::Key_Delete && m_selected >= 0) {
        removeSelected();
        return;
    }

    /* Ctrl+A: выбрать все лучи на экране. */
    if (event->key() == Qt::Key_A && (event->modifiers() & Qt::ControlModifier) && !m_traces.isEmpty()) {
        m_selection.clear();

        for (const RowItem &item : rowItems()) {
            if (item.trace >= 0) {
                m_selection.insert(m_traces[item.trace].path);

                if (m_selected < 0) {
                    m_selected = item.trace;
                }
            }
        }

        updateStatus();
        update();
        return;
    }

    const Qt::KeyboardModifiers modifiers = event->modifiers();
    const bool ctrl = modifiers & Qt::ControlModifier;
    const bool shift = modifiers & Qt::ShiftModifier;
    const bool alt = modifiers & Qt::AltModifier;

    /* Стрелки: со Ctrl - к закладке, без него - X1 (с Shift - X2) на соседнюю смену значения выбранного луча. */
    if ((event->key() == Qt::Key_Right || event->key() == Qt::Key_Left) && !alt) {
        const bool forward = event->key() == Qt::Key_Right;

        if (ctrl) {
            gotoBookmark(forward);
        } else {
            stepToChange(forward, shift ? 1 : 0);
        }

        return;
    }

    /* 1 и 2 ставят X1 и X2 под указателем (липнут к сменам значений, с Alt - не липнут). */
    if ((event->key() == Qt::Key_1 || event->key() == Qt::Key_2) && !ctrl && m_hover) {
        const int index = (event->key() == Qt::Key_1) ? 0 : 1;

        placeCursor(index, m_hoverX, !alt);
        m_nextCursor = index ^ 1;
        return;
    }

    /* I - метка-интервал между X1 и X2. */
    if (event->key() == Qt::Key_I && !ctrl && !alt) {
        promptIntervalMark();
        return;
    }

    /* B - метка-точка в X1, без X1 - под указателем, а без указателя над графиком - на середине окна. */
    if (event->key() == Qt::Key_B && !ctrl && !alt) {
        const TimeUs at = m_cursorSet[0] ? m_cursor[0] : (m_hover ? m_hoverTime : m_viewStart + m_viewSpan / 2);

        promptBookmark(at);
        return;
    }

    QWidget::keyPressEvent(event);
}

void WaveformView::mouseDoubleClickEvent(QMouseEvent *event)
{
    const QPoint pos = eventPos(event);

    /* Двойной щелчок по шкале - закладка. Первое нажатие поставило туда X1: возвращаем его. */
    if (event->button() == Qt::LeftButton && pos.y() < kRuler && pos.x() >= nameWidth() && pos.x() <= plotRect().right()) {
        const TimeUs t = xToTime(pos.x());
        const TimeUs at = (event->modifiers() & Qt::AltModifier) ? t : snapToEdge(t);

        m_dragCursor = -1;
        m_dragCursorButton = Qt::NoButton;
        m_cursorSet[0] = m_rulerPressSet;
        m_cursor[0] = m_rulerPressCursor;
        setResizeCursor(false);
        updateStatus();
        update();
        promptBookmark(at);
        return;
    }

    /* Иначе двойной щелчок - обычное нажатие, как было. */
    QWidget::mouseDoubleClickEvent(event);
}

bool WaveformView::event(QEvent *event)
{
    if (event->type() != QEvent::ToolTip) {
        return QWidget::event(event);
    }

    const auto *help = static_cast<QHelpEvent *>(event);
    const QPoint pos = help->pos();
    QString text;

    if (pos.x() < nameWidth() && pos.y() >= kRuler) {
        const int row = rowAt(pos.y());
        const int header = (row < 0) ? headerAt(pos.y()) : -1;

        if (row >= 0) {
            /* Полный путь: в колонке имя может быть без устройства или укорочено. */
            text = m_traces[row].path;

            if (measure(m_traces[row])) {
                text += QLatin1Char('\n') + measureLine1(m_traces[row]) + QStringLiteral(" (X1 → X2)\n")
                        + measureLine2(m_traces[row]) + QStringLiteral(" между курсорами");
            }
        } else if (header >= 0) {
            text = QStringLiteral("%1\nЩелчок сворачивает или разворачивает группу").arg(m_groupNames[header]);

            if (!m_grouped) {
                text += QStringLiteral("\nПравая кнопка - меню группы; луч можно бросить на заголовок");
            }
        }
    } else if (pos.y() < kRuler) {
        const int flag = flagAt(pos);

        if (flag >= 0) {
            const Mark &mark = m_marks->marks()[flag];

            text = QStringLiteral("Метка %1%2").arg(mark.id).arg(
                mark.author == MarkAuthor::Agent  ? QStringLiteral(" (агент)")
                : mark.author == MarkAuthor::Host ? QStringLiteral(" (программа)")
                                                  : QString());

            if (!mark.text.isEmpty()) {
                text += QLatin1Char('\n') + mark.text;
            }

            text += QLatin1Char('\n') + statusTime(mark.start, 1);

            if (mark.interval) {
                text += QStringLiteral(" – %1 (%2)").arg(statusTime(mark.end, 1), formatDuration(mark.duration()));
            }

            if (!mark.signal.isEmpty()) {
                text += QLatin1Char('\n') + mark.signal;
            }
        }
    }

    if (text.isEmpty()) {
        QToolTip::hideText();
        event->ignore();
    } else {
        QToolTip::showText(help->globalPos(), text, this);
    }

    return true;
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

    menu.addAction(QStringLiteral("Найти значение…"), this, [this, row] { showFindDialog(row); })
        ->setEnabled(m_traces[row].signal >= 0);

    /* Сосед сверху и снизу - по экрану: при группировке это ближайший луч того же устройства. */
    const auto neighbour = [this, row](const int step) {
        const QString key = groupKey(m_traces[row]);

        for (int i = row + step; i >= 0 && i < m_traces.size(); i += step) {
            if (groupKey(m_traces[i]) == key) {
                return i;
            }
        }

        return -1;
    };

    const auto move = [this](const int from, const int to) {
        if (to < 0 || to >= m_traces.size()) {
            return;
        }

        std::swap(m_traces[from], m_traces[to]);
        m_selected = to;
        invalidateRows();
        update();
        emit tracesChanged();
    };

    const int above = neighbour(-1);
    const int below = neighbour(1);

    menu.addSeparator();

    QAction *up = menu.addAction(QStringLiteral("Выше"), this, [move, row, above] { move(row, above); });
    QAction *down = menu.addAction(QStringLiteral("Ниже"), this, [move, row, below] { move(row, below); });

    up->setEnabled(above >= 0);
    down->setEnabled(below >= 0);

    /* Своя группа луча. При группировке по устройствам свои группы не показаны - меню выключено. */
    QMenu *groupMenu = menu.addMenu(QStringLiteral("Группа"));

    groupMenu->setEnabled(!m_grouped);
    /* Меню открыто на одном из нескольких выбранных лучей: группа и «Убрать» относятся ко всем выбранным. */
    QStringList targets;

    for (const int r : dragRows(row)) {
        targets.append(m_traces[r].path);
    }

    groupMenu->addAction(QStringLiteral("Новая группа…"), this, [this, targets] { promptNewGroup(targets); });
    groupMenu->addSeparator();

    const auto addGroupChoice = [&](const QString &text, const QString &group) {
        QAction *action = groupMenu->addAction(text, this, [this, targets, group] { setGroupOfPaths(targets, group); });

        action->setCheckable(true);
        action->setChecked(m_traces[row].group == group);
    };

    addGroupChoice(QStringLiteral("Без группы"), QString());

    for (const QString &group : qAsConst(m_userGroups)) {
        addGroupChoice(group, group);
    }

    menu.addSeparator();
    if (targets.size() > 1) {
        menu.addAction(QStringLiteral("Убрать выбранные (%1)").arg(targets.size()), this, [this] { removeSelected(); });
    } else {
        menu.addAction(QStringLiteral("Убрать"), this, [this, row] { removeTrace(row); });
    }
    menu.addAction(QStringLiteral("Убрать все"), this, [this] { clearTraces(); });

    menu.exec(globalPos);
}

void WaveformView::promptNewGroup(const QStringList &paths)
{
    /* Имя по умолчанию - первое свободное "Группа N". */
    QString suggested;

    for (int n = 1; suggested.isEmpty(); n++) {
        const QString name = QStringLiteral("Группа %1").arg(n);

        if (!m_userGroups.contains(name)) {
            suggested = name;
        }
    }

    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("Новая группа"), QStringLiteral("Название группы:"),
                                               QLineEdit::Normal, suggested, &ok)
                             .trimmed();

    if (!ok || name.isEmpty()) {
        return;
    }

    /* Имя уже занято - луч просто уходит в эту группу. */
    addGroup(name);

    /* Пока диалог был открыт, список лучей мог измениться: лучи ищутся заново по путям. */
    if (!paths.isEmpty()) {
        setGroupOfPaths(paths, name);
    }
}

void WaveformView::showGroupMenu(const int group, const QPoint &globalPos)
{
    if (group < 0 || group >= m_userGroups.size()) {
        return;
    }

    const QString name = m_userGroups[group];
    QMenu menu(this);

    menu.addAction(QStringLiteral("Переименовать…"), this, [this, name] {
        bool ok = false;
        const QString to = QInputDialog::getText(this, QStringLiteral("Группа"), QStringLiteral("Название группы:"),
                                                 QLineEdit::Normal, name, &ok);

        if (ok && !renameGroup(name, to)) {
            setHint(QStringLiteral("Группа не переименована: имя пустое или уже занято"));
        }
    });

    QAction *up = menu.addAction(QStringLiteral("Выше"), this, [this, name, group] { moveGroup(name, group - 1); });
    QAction *down = menu.addAction(QStringLiteral("Ниже"), this, [this, name, group] { moveGroup(name, group + 1); });

    up->setEnabled(group > 0);
    down->setEnabled(group + 1 < m_userGroups.size());

    menu.addSeparator();
    menu.addAction(QStringLiteral("Новая группа…"), this, [this] { promptNewGroup({}); });
    menu.addSeparator();
    menu.addAction(QStringLiteral("Расформировать (лучи останутся)"), this, [this, name] { removeGroup(name); });
    menu.addAction(QStringLiteral("Убрать вместе с лучами"), this, [this, name] { removeGroup(name, true); });
    menu.exec(globalPos);
}

void WaveformView::showFindDialog(const int row)
{
    if (row < 0 || row >= m_traces.size() || m_traces[row].signal < 0) {
        return;
    }

    /* Один диалог на график: второй поиск заменяет первый. */
    if (m_findDialog) {
        m_findDialog->close();
    }

    const QString path = m_traces[row].path;
    const SignalInfo &s = m_registry->signal(m_traces[row].signal);
    const ValueKind kind = s.kind;

    auto *dialog = new QDialog(this);

    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("findValueDialog"));
    dialog->setWindowTitle(QStringLiteral("Найти значение: %1").arg(displayName(m_traces[row])));
    m_findDialog = dialog;

    auto *layout = new QVBoxLayout(dialog);
    auto *conditionRow = new QHBoxLayout;
    auto *op = new QComboBox;
    auto *values = new QComboBox; // имена значений enum
    auto *input = new QLineEdit;  // подстрока или число
    auto *message = new QLabel;

    op->setObjectName(QStringLiteral("findOp"));
    values->setObjectName(QStringLiteral("findValues"));
    input->setObjectName(QStringLiteral("findInput"));
    message->setObjectName(QStringLiteral("findMessage"));

    conditionRow->addWidget(new QLabel(QStringLiteral("Значение")));

    if (kind == ValueKind::Enum) {
        op->addItems({QStringLiteral("="), QStringLiteral("≠")});

        /* Имена словаря по возрастанию кода: в таком порядке их знают по описанию протокола. */
        QList<qint64> codes = s.dict ? s.dict->names.keys() : QList<qint64>();

        std::sort(codes.begin(), codes.end());

        for (const qint64 code : codes) {
            values->addItem(QStringLiteral("%1 (%2)").arg(s.dict->nameOf(code)).arg(code), QVariant::fromValue(code));
        }

        conditionRow->addWidget(op);
        conditionRow->addWidget(values, 1);
        input->hide();
    } else if (kind == ValueKind::Text) {
        input->setPlaceholderText(QStringLiteral("содержит текст"));
        conditionRow->addWidget(input, 1);
        op->hide();
        values->hide();
    } else {
        op->addItems({QStringLiteral("="), QStringLiteral("≠"), QStringLiteral("<"), QStringLiteral(">")});
        input->setPlaceholderText(s.unit.isEmpty() ? QStringLiteral("число")
                                                   : QStringLiteral("число, %1").arg(s.unit));
        conditionRow->addWidget(op);
        conditionRow->addWidget(input, 1);
        values->hide();
    }

    auto *buttons = new QHBoxLayout;
    auto *previous = new QPushButton(QStringLiteral("Найти ранее"));
    auto *next = new QPushButton(QStringLiteral("Найти далее"));
    auto *close = new QPushButton(QStringLiteral("Закрыть"));

    previous->setObjectName(QStringLiteral("findPrevious"));
    next->setObjectName(QStringLiteral("findNext"));
    next->setDefault(true);
    buttons->addStretch(1);
    buttons->addWidget(previous);
    buttons->addWidget(next);
    buttons->addWidget(close);

    layout->addLayout(conditionRow);
    layout->addWidget(message);
    layout->addLayout(buttons);

    const auto search = [this, path, kind, op, values, input, message](const bool forward) {
        ValueQuery query;

        if (kind == ValueKind::Enum) {
            if (values->currentIndex() < 0) {
                message->setText(QStringLiteral("У сигнала нет имён значений"));
                return;
            }

            query.op = (op->currentIndex() == 1) ? ValueQuery::Op::NotEqual : ValueQuery::Op::Equal;
            query.code = values->currentData().toLongLong();
        } else if (kind == ValueKind::Text) {
            query.op = ValueQuery::Op::Contains;
            query.text = input->text();
        } else {
            /* Дробную часть пишут и через точку, и через запятую. */
            bool ok = false;

            query.number = input->text().trimmed().replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&ok);

            if (!ok) {
                message->setText(QStringLiteral("Введите число"));
                return;
            }

            static const ValueQuery::Op ops[] = {ValueQuery::Op::Equal, ValueQuery::Op::NotEqual, ValueQuery::Op::Less,
                                                 ValueQuery::Op::Greater};

            query.op = ops[qBound(0, op->currentIndex(), 3)];
        }

        /* Строка луча могла смениться, пока диалог открыт: ищем по пути. */
        const int current = tracePaths().indexOf(path);

        if (current < 0) {
            message->setText(QStringLiteral("Луча больше нет на графике"));
            return;
        }

        const bool found = findValue(current, query, forward);

        message->setText(found ? QString() : m_hint);
    };

    connect(previous, &QPushButton::clicked, dialog, [search] { search(false); });
    connect(next, &QPushButton::clicked, dialog, [search] { search(true); });
    connect(close, &QPushButton::clicked, dialog, &QDialog::close);

    dialog->show();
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

QColor WaveformView::lineColor(const Trace &trace) const
{
    return colors().palette[((trace.color % kPaletteSize) + kPaletteSize) % kPaletteSize];
}

void WaveformView::setDarkTheme(const bool dark)
{
    if (m_dark == dark) {
        return;
    }

    m_dark = dark;
    update();
}

void WaveformView::setHint(const QString &text)
{
    if (m_hint == text) {
        return;
    }

    m_hint = text;
    updateStatus();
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

bool WaveformView::measure(Trace &trace)
{
    if (!m_cursorSet[0] || !m_cursorSet[1] || trace.signal < 0) {
        return false;
    }

    const SignalInfo &s = m_registry->signal(trace.signal);
    const int deviceId = m_registry->group(s.group).device;
    const QVector<AxisSpan> &spans = spansFor(deviceId, m_registry->now());
    const TimeUs spanEnd = spans.isEmpty() ? 0 : spans.last().end;

    /*
     * Ключ кэша - всё, от чего зависит ответ. При идущем приёме ревизия меняется
     * каждый кадр, но пересчёт - четыре деления пополам на луч, а не проход истории.
     */
    if (trace.measureValid && trace.measureFrom == m_cursor[0] && trace.measureTo == m_cursor[1]
        && trace.measureRevision == m_registry->revision() && trace.measureSpanEnd == spanEnd
        && trace.measureMode == m_mode && trace.measureSignal == trace.signal) {
        return true;
    }

    const TraceReader reader(s.series, m_registry->device(deviceId).clock, m_mode);
    const TimeUs from = qMin(m_cursor[0], m_cursor[1]);
    const TimeUs to = qMax(m_cursor[0], m_cursor[1]);

    trace.known1 = valueAtTime(reader, spans, m_cursor[0], trace.value1);
    trace.known2 = valueAtTime(reader, spans, m_cursor[1], trace.value2);

    /*
     * В истории только смены значения: смен в (from, to] столько, сколько там
     * отсчётов, - разность номеров первых отсчётов позже to и позже from. Самый
     * первый отсчёт сигнала - появление значения, а не смена, его не считаем.
     */
    const int afterFrom = qMax(1, reader.lowerBound(from + 1));
    const int afterTo = reader.lowerBound(to + 1);

    trace.changes = qMax(0, afterTo - afterFrom);
    trace.measureFrom = m_cursor[0];
    trace.measureTo = m_cursor[1];
    trace.measureRevision = m_registry->revision();
    trace.measureSpanEnd = spanEnd;
    trace.measureMode = m_mode;
    trace.measureSignal = trace.signal;
    trace.measureValid = true;

    return true;
}

QString WaveformView::measureLine1(const Trace &trace) const
{
    const SignalInfo &s = m_registry->signal(trace.signal);
    const QString dash = QStringLiteral("—");

    return QStringLiteral("%1 → %2").arg(trace.known1 ? shortValue(s, trace.value1) : dash,
                                        trace.known2 ? shortValue(s, trace.value2) : dash);
}

QString WaveformView::measureLine2(const Trace &trace) const
{
    const SignalInfo &s = m_registry->signal(trace.signal);
    const QString changes = changesText(trace.changes);

    if (!hasDifference(s) || !trace.known1 || !trace.known2) {
        return changes;
    }

    const double delta = Registry::toNumber(s, trace.value2) - Registry::toNumber(s, trace.value1);

    return QStringLiteral("Δ %1 · %2").arg(signedNumber(s, delta), changes);
}

QString WaveformView::traceMeasureText(const int row)
{
    if (row < 0 || row >= m_traces.size() || !measure(m_traces[row])) {
        return QString();
    }

    return measureLine1(m_traces[row]) + QStringLiteral(" · ") + measureLine2(m_traces[row]);
}

int WaveformView::traceChangeCount(const int row)
{
    if (row < 0 || row >= m_traces.size() || !measure(m_traces[row])) {
        return -1;
    }

    return m_traces[row].changes;
}

void WaveformView::reveal(const TimeUs t)
{
    if (t >= m_viewStart && t <= m_viewStart + m_viewSpan) {
        update();
        return;
    }

    /* Окно встаёт серединой на найденное: слева и справа видно, что было до и после. */
    setView(t - m_viewSpan / 2, m_viewSpan);

    if (m_hover) {
        m_hoverTime = xToTime(m_hoverX);
    }

    updateStatus();
}

bool WaveformView::stepToChange(const bool forward, const int cursorIndex)
{
    const int index = (cursorIndex == 1) ? 1 : 0;

    if (m_selected < 0 || m_selected >= m_traces.size()) {
        setHint(QStringLiteral("Выберите луч щелчком по имени: стрелки ищут смены его значения"));
        return false;
    }

    const Trace &trace = m_traces[m_selected];

    if (trace.signal < 0) {
        setHint(QStringLiteral("Сигнала луча ещё нет"));
        return false;
    }

    const SignalInfo &s = m_registry->signal(trace.signal);
    const TraceReader reader(s.series, m_registry->device(m_registry->group(s.group).device).clock, m_mode);
    const TimeUs from = m_cursorSet[index] ? m_cursor[index] : m_viewStart + m_viewSpan / 2;

    /* Смена - сохранённый отсчёт: строго правее - первый позже from, строго левее - последний раньше. */
    const int i = forward ? reader.lowerBound(from + 1) : reader.lowerBound(from) - 1;

    if (i < 0 || i >= reader.size()) {
        setHint(forward ? QStringLiteral("Правее смен значения нет") : QStringLiteral("Левее смен значения нет"));
        return false;
    }

    const TimeUs t = reader.timeAt(i);

    m_hint.clear();
    placeCursorAt(index, t);
    reveal(t);

    return true;
}

bool WaveformView::findValue(const int row, const ValueQuery &query, const bool forward)
{
    if (row < 0 || row >= m_traces.size() || m_traces[row].signal < 0) {
        setHint(QStringLiteral("Сигнала луча ещё нет"));
        return false;
    }

    const Trace &trace = m_traces[row];
    const SignalInfo &s = m_registry->signal(trace.signal);
    const TraceReader reader(s.series, m_registry->device(m_registry->group(s.group).device).clock, m_mode);

    /* Без X1 поиск идёт от начала окна, и отрезок, начатый ровно там, тоже годится. */
    const TimeUs from = m_cursorSet[0] ? m_cursor[0] : m_viewStart;
    const bool inclusive = !m_cursorSet[0] && forward;
    TimeUs found = 0;

    if (!findValueStart(reader, s, query, from, forward, inclusive, found)) {
        setHint(QStringLiteral("%1: %2 такого значения нет")
                    .arg(displayName(trace), forward ? QStringLiteral("правее") : QStringLiteral("левее")));
        return false;
    }

    m_hint.clear();
    placeCursorAt(0, found);
    reveal(found);

    return true;
}

void WaveformView::setMarks(MarkStore *marks)
{
    MarkStore *next = marks ? marks : m_ownMarks;

    if (next == m_marks) {
        return;
    }

    disconnect(m_marks, nullptr, this, nullptr);
    m_marks = next;
    connect(m_marks, &MarkStore::changed, this, [this] {
        update();
        emit bookmarksChanged();
    });
    update();
    emit bookmarksChanged();
}

QVector<Bookmark> WaveformView::bookmarks() const
{
    QVector<Bookmark> result;

    for (const Mark &mark : m_marks->marks()) {
        Bookmark bookmark;

        bookmark.time = mark.start;
        bookmark.label = mark.text;
        result.append(bookmark);
    }

    return result;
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
    if (m_selected >= 0 && m_selected < m_traces.size()) {
        mark.signal = m_traces[m_selected].path;
    }

    return m_marks->add(mark);
}

int WaveformView::addBookmark(const TimeUs time, const QString &label)
{
    const int id = addPointMark(time, QString(), label);
    const QVector<Mark> &marks = m_marks->marks();

    for (int i = 0; i < marks.size(); i++) {
        if (marks[i].id == id) {
            return i;
        }
    }

    return -1;
}

void WaveformView::removeBookmark(const int index)
{
    if (index >= 0 && index < m_marks->marks().size()) {
        m_marks->remove(m_marks->marks()[index].id);
    }
}

void WaveformView::renameBookmark(const int index, const QString &label)
{
    if (index < 0 || index >= m_marks->marks().size()) {
        return;
    }

    Mark mark = m_marks->marks()[index];

    mark.text = label;
    m_marks->update(mark);
}

bool WaveformView::gotoBookmark(const bool forward)
{
    const QVector<Mark> &marks = m_marks->marks();
    const TimeUs centre = m_viewStart + m_viewSpan / 2;
    int target = -1;

    for (int i = 0; i < marks.size(); i++) {
        const TimeUs t = marks[i].start;

        if (!marks[i].visible) {
            continue;
        }

        if (forward && t > centre) {
            target = i;
            break;
        }

        if (!forward && t < centre) {
            target = i;
        }
    }

    if (target < 0) {
        setHint(marks.isEmpty() ? QStringLiteral("Меток нет: B ставит метку")
                                : (forward ? QStringLiteral("Правее меток нет") : QStringLiteral("Левее меток нет")));
        return false;
    }

    m_hint.clear();
    setView(marks[target].start - m_viewSpan / 2, m_viewSpan);

    if (m_hover) {
        m_hoverTime = xToTime(m_hoverX);
    }

    updateStatus();

    return true;
}

void WaveformView::showRange(const TimeUs from, const TimeUs to)
{
    const TimeUs start = qMin(from, to);
    const TimeUs length = qMax(from, to) - start;

    setFollow(false);

    if (length * 10 > m_viewSpan * 8) {
        /* Отрезок не помещается в окно с запасом: окно растягивается под него, с полями по десятой части. */
        setView(start - length / 10, length + length / 5);
    } else if (start < m_viewStart || start + length > m_viewStart + m_viewSpan) {
        setView(start + length / 2 - m_viewSpan / 2, m_viewSpan);
    }

    if (m_hover) {
        m_hoverTime = xToTime(m_hoverX);
    }

    updateStatus();
    update();
}

bool WaveformView::showMark(const int id)
{
    const Mark *mark = m_marks->find(id);

    if (!mark) {
        return false;
    }

    showRange(mark->start, mark->end);

    return true;
}

bool WaveformView::measureMark(const int id)
{
    const Mark *mark = m_marks->find(id);

    if (!mark) {
        return false;
    }

    m_cursor[0] = mark->start;
    m_cursorSet[0] = true;
    m_cursorSet[1] = mark->interval;

    if (mark->interval) {
        m_cursor[1] = mark->end;
    }

    m_nextCursor = 0;
    showRange(mark->start, mark->end);

    return true;
}

void WaveformView::promptBookmark(const TimeUs time)
{
    promptPointMark(time, QString());
}

void WaveformView::promptPointMark(const TimeUs time, const QString &signal)
{
    bool ok = false;
    const QString text = QInputDialog::getText(this, QStringLiteral("Метка"),
                                               QStringLiteral("Описание метки (можно оставить пустым):"),
                                               QLineEdit::Normal, QString(), &ok);

    if (ok) {
        addPointMark(time, signal, text.trimmed());
    }
}

void WaveformView::promptIntervalMark()
{
    if (!m_cursorSet[0] || !m_cursorSet[1]) {
        setHint(QStringLiteral("Интервал ставится между курсорами: сначала поставьте X1 и X2"));
        return;
    }

    bool ok = false;
    const QString text = QInputDialog::getText(this, QStringLiteral("Метка-интервал"),
                                               QStringLiteral("Описание интервала X1–X2 (можно оставить пустым):"),
                                               QLineEdit::Normal, QString(), &ok);

    if (ok) {
        addIntervalMark(text.trimmed());
    }
}

QMenu *WaveformView::createPlotMenu(const QPoint &pos, const bool snap)
{
    auto *menu = new QMenu(this);
    const int x = pos.x();
    const int row = rowAt(pos.y());
    const TimeUs raw = xToTime(x);
    const TimeUs time = snap ? snapToEdge(raw) : raw;
    const QString signal = (row >= 0) ? m_traces[row].path : QString();
    const bool both = m_cursorSet[0] && m_cursorSet[1];

    const auto add = [&](const QString &text, const char *name, const std::function<void()> &slot) {
        QAction *action = menu->addAction(text);

        action->setObjectName(QLatin1String(name));
        connect(action, &QAction::triggered, this, slot);

        return action;
    };

    add(QStringLiteral("X1 сюда\t1"), "plotMenuX1", [this, x, snap] {
        placeCursor(0, x, snap);
        m_nextCursor = 1;
    });
    add(QStringLiteral("X2 сюда\t2"), "plotMenuX2", [this, x, snap] {
        placeCursor(1, x, snap);
        m_nextCursor = 0;
    });
    menu->addSeparator();
    add(QStringLiteral("Метка здесь…\tB"), "plotMenuPoint", [this, time, signal] { promptPointMark(time, signal); });
    add(QStringLiteral("Метка на интервал X1–X2…\tI"), "plotMenuInterval", [this] { promptIntervalMark(); })
        ->setEnabled(both);
    menu->addSeparator();
    add(QStringLiteral("Скопировать ссылку на момент"), "plotMenuCopy",
        [time, signal] { QGuiApplication::clipboard()->setText(momentReference(time, signal)); });
    menu->addSeparator();
    add(QStringLiteral("Убрать курсоры"), "plotMenuClearCursors", [this] { clearCursors(); })
        ->setEnabled(m_cursorSet[0] || m_cursorSet[1]);

    return menu;
}

void WaveformView::showBookmarkMenu(const int index, const QPoint &globalPos)
{
    if (index < 0 || index >= m_marks->marks().size()) {
        return;
    }

    const Mark mark = m_marks->marks()[index];
    const int id = mark.id;
    QMenu menu(this);

    emit markActivated(id);

    menu.addAction(QStringLiteral("Изменить описание…"), this, [this, id] {
        const Mark *current = m_marks->find(id);

        if (!current) {
            return;
        }

        bool ok = false;
        const QString text = QInputDialog::getText(this, QStringLiteral("Метка %1").arg(id),
                                                   QStringLiteral("Описание метки (можно оставить пустым):"),
                                                   QLineEdit::Normal, current->text, &ok);

        /* Пока диалог был открыт, метку могли изменить или убрать: берём её заново. */
        if (const Mark *now = ok ? m_marks->find(id) : nullptr) {
            Mark updated = *now;

            updated.text = text.trimmed();
            m_marks->update(updated);
        }
    });
    menu.addAction(mark.interval ? QStringLiteral("Поставить X1–X2 на границы") : QStringLiteral("Поставить X1 на метку"),
                   this, [this, id] { measureMark(id); });
    menu.addAction(QStringLiteral("Задать границы по X1–X2"), this, [this, id] {
        if (const Mark *now = m_marks->find(id)) {
            Mark updated = *now;

            updated.interval = true;
            updated.start = qMin(m_cursor[0], m_cursor[1]);
            updated.end = qMax(m_cursor[0], m_cursor[1]);
            m_marks->update(updated);
        }
    })->setEnabled(m_cursorSet[0] && m_cursorSet[1]);
    menu.addAction(QStringLiteral("Скопировать ссылку"), this, [this, id] {
        if (const Mark *now = m_marks->find(id)) {
            QGuiApplication::clipboard()->setText(markReference(*now));
        }
    });
    menu.addSeparator();
    menu.addAction(QStringLiteral("Скрыть"), this, [this, id] {
        if (const Mark *now = m_marks->find(id)) {
            Mark updated = *now;

            updated.visible = false;
            m_marks->update(updated);
        }
    });
    menu.addAction(QStringLiteral("Удалить"), this, [this, id] { m_marks->remove(id); });
    menu.exec(globalPos);
}

void WaveformView::finishSelection(const int x)
{
    const QRect plot = plotRect();
    const int x0 = qBound(plot.left(), qMin(m_selectFromX, x), plot.right() + 1);
    const int x1 = qBound(plot.left(), qMax(m_selectFromX, x), plot.right() + 1);

    m_selecting = false;
    update();

    /* Узкое выделение - скорее дрогнувшая рука: масштаб не трогаем. */
    if (x1 - x0 < kMinSelectPx) {
        return;
    }

    const TimeUs from = xToTime(x0);

    setView(from, xToTime(x1) - from);

    if (m_hover) {
        m_hoverTime = xToTime(m_hoverX);
    }

    updateStatus();
}

QString WaveformView::helpText()
{
    return QStringLiteral(
        "Мышь над графиком:\n"
        "  указатель над лучом - плашка со значением в этом месте;\n"
        "  колесо - масштаб вокруг указателя;\n"
        "  левая кнопка с протяжкой - сдвиг окна (выключает слежение);\n"
        "  Shift + левая кнопка с протяжкой - выделить участок и показать его во всё окно;\n"
        "  правая кнопка - меню: X1 сюда, X2 сюда, метка здесь, метка на интервал X1–X2, ссылка на момент;\n"
        "  средняя кнопка - курсоры X1 и X2 по очереди (липнут к сменам значений, Alt - не липнут);\n"
        "  левая кнопка у линии курсора - перетащить курсор.\n"
        "Шкала времени сверху:\n"
        "  левая кнопка - X1, правая - X2 (можно вести, не отпуская);\n"
        "  двойной щелчок - метка; правая кнопка по флажку метки - описание, курсоры на метку, ссылка, удалить.\n"
        "Колонка имён:\n"
        "  щелчок - выбрать луч, протяжка по вертикали - переставить;\n"
        "  Ctrl + щелчок - добавить луч к выбранным или убрать, Shift + щелчок - выбрать подряд, Ctrl+A - все;\n"
        "  выбранные лучи переставляются, уходят в группу и убираются (Delete) вместе;\n"
        "  граница между именами и графиком тянется мышью - колонка имён шире или уже;\n"
        "  правая кнопка - меню луча: вид, порядок, «Найти значение…», убрать;\n"
        "  щелчок по заголовку группы - свернуть или развернуть;\n"
        "  свои группы: правая кнопка по лучу - «Группа», по пустому месту - «Новая группа…»;\n"
        "  луч, брошенный на заголовок группы, уходит в неё; брошенный ниже всего списка - выходит из группы;\n"
        "  правая кнопка по заголовку своей группы - переименовать, передвинуть, расформировать;\n"
        "  колесо - прокрутка списка.\n"
        "Клавиши (фокус на графике):\n"
        "  → / ← - X1 на следующую / предыдущую смену значения выбранного луча;\n"
        "  Shift + → / ← - то же для X2;\n"
        "  1 и 2 - курсоры X1 и X2 под указателем;\n"
        "  Ctrl + → / ← - к следующей / предыдущей метке;\n"
        "  B - метка-точка в X1 (без X1 - под указателем); I - метка-интервал между X1 и X2;\n"
        "  Delete - убрать выбранный луч; Esc - отменить перетаскивание или выделение.\n"
        "Когда стоят оба курсора, справа от имени луча - значения в X1 и X2,\n"
        "разность (у чисел) и число смен значения между курсорами.");
}

} // namespace um
