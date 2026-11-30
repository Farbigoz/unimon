/* WaveformView: рисование - кадр, шкала, строки лучей и заголовков, курсоры и флажки меток, цвета тем. */

#include "unimon/app/waveformview_p.h"

#include "unimon/core/timeformat.h"

#include <QPainter>
#include <QScrollBar>

#include <algorithm>
#include <cmath>
#include <limits>

namespace um {

using namespace waveform;

namespace {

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

QString waveform::shortValue(const SignalInfo &signal, const qint64 value)
{
    if (signal.kind == ValueKind::Enum && signal.dict) {
        const QString name = signal.dict->nameOf(value);

        if (!name.isEmpty()) {
            return name;
        }
    }

    return Registry::formatValue(signal, value);
}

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

QRect stateLabelRect(const QRect &box, const QRect &visible)
{
    const int left = qMax(box.left(), visible.left()) + 4;
    const int right = qMin(box.right(), visible.right()) - 3;

    return QRect(QPoint(left, box.top()), QPoint(right, box.bottom()));
}

QColor WaveformView::lineColor(const Trace &trace) const
{
    return colors().palette[((trace.color % kPaletteSize) + kPaletteSize) % kPaletteSize];
}

void WaveformView::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const TimeUs now = m_registry->now();

    if (m_follow) {
        followTo(now);
    }

    m_spanCache.clear();

    /* Большой архив: узкое окно просит подробный участок (в фоне; готовый или загружаемый не перезапрашивается). */
    if (archiveActive()) {
        m_archive->request(m_axis.start(), m_axis.end());
    }

    /* Вид сигнала (а с ним высота строки) может смениться с новой схемой: строки считаем раз за кадр заново. */
    m_layout.invalidateRows();

    const QRect plot = plotRect();
    const Colors &c = colors();
    const QVector<Flag> flags = markFlags();

    p.fillRect(rect(), c.background);
    p.fillRect(0, kRuler(), nameWidth(), height() - kRuler(), c.panel);

    if (archiveActive()) {
        drawArchiveTint(p, plot);
    }

    drawRuler(p, plot, flags);

    if (m_layout.count() == 0) {
        p.setPen(c.dim);
        p.drawText(plot, Qt::AlignCenter | Qt::TextWordWrap,
                   QStringLiteral("Перетащите сюда сигналы из дерева\nили дважды щёлкните по сигналу"));
    }

    p.save();
    p.setClipRect(0, kRuler(), width(), plot.height());

    for (const RowItem &item : m_layout.rowItems()) {
        const int top = kRuler() - m_scroll->value() + item.top;

        if (top + item.height < kRuler() || top > height()) {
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

    if (archiveActive()) {
        drawArchiveBadge(p, plot);
    }

    p.setPen(c.grid);
    p.drawLine(nameWidth() - 1, 0, nameWidth() - 1, height());
    p.drawLine(0, kRuler() - 1, width(), kRuler() - 1);

    /* Место, куда встанет перетаскиваемый луч: линия между лучами во всю ширину. */
    if (m_rowDragActive && !m_layout.grouped()) {
        /* Рамка вокруг заголовка, на который бросают, или линия там, куда встанет луч. */
        if (m_dropHeader >= 0 && m_dropHeader < m_layout.headerNames().size()) {
            const QRect header = groupHeaderRect(m_layout.headerNames()[m_dropHeader]);

            p.setPen(QPen(c.dropLine, 2));
            p.setBrush(Qt::NoBrush);
            p.drawRect(header.adjusted(1, 1, -(width() - plot.right()), -2));
        } else if (m_dropLineY >= 0) {
            const int y = qBound(kRuler(), m_dropLineY, plot.bottom());

            p.fillRect(0, y - 1, plot.right() + 1, 3, c.dropLine);
        }
    } else if (m_rowDragActive && m_rowDropIndex >= 0) {
        const int y = qBound(kRuler(), insertionY(m_rowDropIndex), plot.bottom());

        p.fillRect(0, y - 1, plot.right() + 1, 3, c.dropLine);
    }

    /* Выделяемый участок: полупрозрачная полоса во всю высоту графика. */
    if (m_selecting) {
        const int x0 = qBound(plot.left(), qMin(m_selectFromX, m_selectToX), plot.right());
        const int x1 = qBound(plot.left(), qMax(m_selectFromX, m_selectToX), plot.right());
        QColor border = c.selection;

        border.setAlpha(200);
        p.fillRect(QRect(x0, kRuler(), x1 - x0 + 1, plot.height()), c.selection);
        p.setPen(border);
        p.drawLine(x0, kRuler(), x0, plot.bottom());
        p.drawLine(x1, kRuler(), x1, plot.bottom());
    }

    /* Начало захвата по часам ПК может появиться само: цена деления реального времени тогда другая. */
    updateScale();
}

void WaveformView::drawRuler(QPainter &p, const QRect &plot, const QVector<Flag> &flags)
{
    const Colors &c = colors();

    p.fillRect(0, 0, width(), kRuler(), c.panel);

    const LabelClock clock = labelClock();
    const bool wall = clock.active();
    const QString unit = wall ? QStringLiteral("чч:мм:сс") : QStringLiteral("с");
    const QString title = QStringLiteral("%1, %2").arg(
        m_mode == TimeMode::Device ? QStringLiteral("время устройств") : QStringLiteral("время ПК"), unit);

    p.setPen(c.dim);

    if (m_wallClock && !wall) {
        /* Реальное время выбрано, но начала захвата по часам ПК нет: шкала от начала, и это сказано прямо. */
        p.drawText(QRect(uiPx(8), uiPx(1), nameWidth() - uiPx(16), uiPx(13)), Qt::AlignVCenter | Qt::AlignLeft, title);
        p.setPen(c.restart);
        p.drawText(QRect(uiPx(8), uiPx(14), nameWidth() - uiPx(16), uiPx(13)), Qt::AlignVCenter | Qt::AlignLeft,
                   QStringLiteral("реальное время неизвестно"));
    } else {
        p.drawText(QRect(uiPx(8), 0, nameWidth() - uiPx(16), kRuler()), Qt::AlignVCenter | Qt::AlignLeft, title);
    }

    const RulerScale scale = rulerScale();

    if (!scale.valid) {
        return;
    }

    const TimeUs end = m_axis.end();
    const QFontMetrics fm(p.font());

    p.save();
    p.setClipRect(plot.left(), 0, plot.width(), height());

    /* Деления считаются во "времени подписи" u = t + offset: в реальном времени они стоят на круглых часах и минутах. */
    for (TimeUs u = TimeAxis::floorTo(m_axis.start() + scale.offset, scale.ticks.minorStep); u - scale.offset <= end;
         u += scale.ticks.minorStep) {
        const int x = static_cast<int>(std::lround(timeToX(u - scale.offset)));
        const bool major = (TimeAxis::floorTo(u, scale.ticks.majorStep) == u);

        if (major) {
            const QString label = TimeAxis::tickLabel(u, scale.ticks.majorStep, clock);

            p.setPen(c.grid);
            p.drawLine(x, kRuler(), x, plot.bottom());
            p.setPen(c.dim);
            p.drawLine(x, kRuler() - uiPx(10), x, kRuler() - 1);

            /* Подпись, на которую лёг флажок закладки, не пишем: две надписи друг на друге не читаются. */
            const QRect labelRect(x + uiPx(4), kRuler() - uiPx(10) - fm.ascent(), fm.horizontalAdvance(label), fm.height());
            const bool covered = std::any_of(flags.cbegin(), flags.cend(),
                                             [&labelRect](const Flag &f) { return f.plate.intersects(labelRect); });

            if (!covered) {
                p.setPen(c.text);
                p.drawText(x + uiPx(4), kRuler() - uiPx(10), label);
            }
        } else {
            p.setPen(c.dim);
            p.drawLine(x, kRuler() - uiPx(4), x, kRuler() - 1);
        }
    }

    p.restore();
}

void WaveformView::drawRow(QPainter &p, const int row, const QRect &plot, const TimeUs now)
{
    Trace &trace = m_layout.trace(row);
    const int top = rowTop(row);
    const int h = m_layout.rowHeight(trace);

    if (top + h < kRuler() || top > height()) {
        return;
    }

    const QRect r(plot.left(), top, plot.width(), h);
    const Colors &c = colors();
    const QColor color = lineColor(trace);
    QString valueText;
    QString scaleText;

    if (m_layout.isSelected(row)) {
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

        collectTraceRuns(trace, spans, m_runs);

        switch (m_layout.effectiveStyle(trace)) {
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

        valueText = archiveActive() ? archiveValueLabel(trace) : valueLabel(s, spans, reader);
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

    const QRect nameRect(uiPx(8), top, nameWidth() - uiPx(24) - valueWidth, kLabelHeight());
    const QRect valueRect(nameWidth() - uiPx(8) - valueWidth, top, valueWidth, kLabelHeight());
    const bool shortName = m_layout.shortNames();

    /* Имя меняется редко, а укорачивание - та же раскладка текста: пересчитываем, только если сменилась ширина или вид. */
    if (trace.elidedWidth != nameRect.width() || trace.elidedShort != shortName) {
        trace.elidedWidth = nameRect.width();
        trace.elidedShort = shortName;
        trace.elidedName = fm.elidedText(m_layout.displayName(trace), Qt::ElideLeft, nameRect.width());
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
        const int half = kLabelHeight() / 2;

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
        p.drawText(uiPx(8), top + kLabelHeight() - uiPx(4) + fm.ascent(),
                   fm.elidedText(scaleText, Qt::ElideRight, nameWidth() - uiPx(16)));
    }

    p.setPen(c.grid);
    p.drawLine(0, top + h - 1, width(), top + h - 1);
}

void WaveformView::drawHeader(QPainter &p, const RowItem &item, const QRect &plot)
{
    const Colors &c = colors();
    const int top = kRuler() - m_scroll->value() + item.top;
    const QString &device = m_layout.headerNames()[item.group];
    const bool collapsed = m_layout.groupCollapsed(device);
    const QFontMetrics fm(p.font());
    int count = 0;

    for (const Trace &trace : m_layout.traces()) {
        if (m_layout.groupKey(trace) == device) {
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
    const int yHigh = r.top() + uiPx(6);
    const int yLow = r.bottom() - uiPx(6);
    QColor fill = color;
    QColor dense = color;
    bool havePrev = false;
    TimeUs prevEnd = 0;
    int prevY = yLow;

    fill.setAlpha(55);
    dense.setAlpha(150);

    const XMap xOf(plotRect(), m_axis.start(), m_axis.span());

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
    p.setPen(QPen(color, kTraceWidth()));
    p.drawLines(lines);
}

void WaveformView::drawState(QPainter &p, const QRect &r, const QColor &color, const SignalInfo &signal)
{
    const int y0 = r.top() + uiPx(4);
    const int boxHeight = r.height() - uiPx(9);
    const QFontMetrics fm(p.font());

    /* У enum и строк цвет даёт значение, чтобы одно состояние одинаково читалось на всех лучах. */
    const bool byValue = signal.kind == ValueKind::Enum || signal.kind == ValueKind::Text;
    const XMap xOf(plotRect(), m_axis.start(), m_axis.span());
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

    const int bottom = r.bottom() - uiPx(6);
    const int span = r.height() - uiPx(13);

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
    const XMap xOf(plotRect(), m_axis.start(), m_axis.span());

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
    p.setPen(QPen(color, kTraceWidth()));
    p.drawLines(lines);
}

void WaveformView::drawCursors(QPainter &p, const QRect &plot, const QVector<Flag> &flags)
{
    const Colors &c = colors();

    /* Метки за краями окна не рисуются вовсе: иначе их подписи торчали бы у края шкалы. */
    const TimeUs viewEnd = m_axis.end();
    const auto inView = [this, viewEnd](const TimeUs t) { return t >= m_axis.start() && t <= viewEnd; };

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
            p.drawLine(x, 2, x, kRuler() - 1);
            p.drawText(x + uiPx(4), uiPx(12), QStringLiteral("⟳ %1").arg(m_registry->device(it.key()).name));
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
            const QColor base = flag.agent ? c.agentMark : c.mark;
            QColor line = base;
            QColor band = base;

            line.setAlpha(150);
            band.setAlpha(26);

            if (flag.interval) {
                p.fillRect(QRect(QPoint(flag.x, kRuler()), QPoint(flag.x2, plot.bottom())), band);
                p.setPen(QPen(base, 2));
                p.drawLine(flag.x, kFlagHeight() + uiPx(3), flag.x2, kFlagHeight() + uiPx(3));
            }

            p.setPen(QPen(line, 1, Qt::DashLine));

            if (flag.startShown) {
                p.drawLine(flag.x, flag.plate.bottom() + 1, flag.x, plot.bottom());
            }

            if (flag.interval && flag.endShown) {
                p.drawLine(flag.x2, kFlagHeight() + uiPx(3), flag.x2, plot.bottom());
            }

            p.fillRect(flag.plate, base);

            if (!flag.text.isEmpty()) {
                p.setPen(c.markText);
                drawTextLine(p, fm, flag.plate.adjusted(uiPx(3), 0, 0, 0), flag.text);
            }

            if (flag.startShown && !flag.signal.isEmpty()) {
                for (int row = 0; row < m_layout.count(); row++) {
                    if (m_layout.trace(row).path != flag.signal || !rowVisible(row)) {
                        continue;
                    }

                    const int top = qMax(rowTop(row), kRuler());
                    QPolygonF pointer;

                    pointer << QPointF(flag.x - uiPx(5), top) << QPointF(flag.x + uiPx(5), top) << QPointF(flag.x, top + uiPx(7));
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
        p.drawLine(x, kRuler(), x, plot.bottom());
    }

    for (int i = 0; i < 2; i++) {
        if (!m_cursorSet[i] || !inView(m_cursor[i])) {
            continue;
        }

        const int x = static_cast<int>(std::lround(timeToX(m_cursor[i])));
        const QRect label(x + 1, kRuler() - uiPx(14), uiPx(20), uiPx(13));

        p.setPen(c.cursor[i]);
        p.drawLine(x, kRuler() - uiPx(14), x, plot.bottom());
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

        const QRect plate(QPoint(qMax(x, plot.left()), qMax(y, kRuler())), size);

        p.setPen(c.dim);
        p.setBrush(c.header);
        p.drawRect(plate.adjusted(0, 0, -1, -1));
        p.setPen(c.text);
        p.drawText(plate, Qt::AlignCenter, hoverText);
    }

    p.restore();
}

QVector<WaveformView::Flag> WaveformView::markFlags() const
{
    QVector<Flag> flags;
    const QVector<Mark> &marks = m_marks->marks();

    if (marks.isEmpty()) {
        return flags;
    }

    const QRect plot = plotRect();
    const TimeUs viewEnd = m_axis.end();
    const QFontMetrics fm(font());

    for (int i = 0; i < marks.size(); i++) {
        const Mark &mark = marks[i];

        if (!mark.visible || mark.end < m_axis.start() || mark.start > viewEnd) {
            continue;
        }

        Flag flag;

        flag.index = i;
        flag.id = mark.id;
        flag.interval = mark.interval;
        flag.agent = (mark.author == MarkAuthor::Agent);
        flag.signal = mark.signal;
        flag.startShown = (mark.start >= m_axis.start());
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
        const int available = qMin(kFlagMaxWidth(), room) - uiPx(6);
        int width = uiPx(8);

        flag.text = (available >= fm.horizontalAdvance(QStringLiteral("…")) * 2)
                        ? fm.elidedText(flag.text, Qt::ElideRight, available)
                        : QString();
        width = flag.text.isEmpty() ? uiPx(8) : fm.horizontalAdvance(flag.text) + uiPx(6);
        flag.plate = QRect(flag.x, 1, qMax(uiPx(3), qMin(width, room)), kFlagHeight());
    }

    return flags;
}

int WaveformView::flagAt(const QPoint &pos) const
{
    for (const Flag &flag : markFlags()) {
        /* Флажок и древко на шкале: в узкий флажок без подписи попасть иначе трудно. */
        if (flag.plate.adjusted(-uiPx(3), 0, 0, 0).contains(pos)
            || (qAbs(pos.x() - flag.x) <= uiPx(3) && pos.y() >= 0 && pos.y() < kRuler())) {
            return flag.index;
        }
    }

    return -1;
}

} // namespace um
