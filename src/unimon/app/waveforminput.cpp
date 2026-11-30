/*
 * WaveformView: мышь, клавиатура и колесо - курсоры, сдвиг окна, выделение участка,
 * выбор и перестановка лучей, ширина колонки имён, подсказки, сигналы, брошенные из дерева.
 */

#include "unimon/app/waveformview_p.h"

#include "unimon/core/timeformat.h"

#include <QDragEnterEvent>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QScrollBar>
#include <QTimer>
#include <QToolTip>
#include <QWheelEvent>

#include <cmath>

namespace um {

using namespace waveform;

namespace {

template <class Event>
QPoint eventPos(const Event *event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->position().toPoint();
#else
    return event->pos();
#endif
}

} // namespace

bool WaveformView::nearNameBorder(const QPoint &pos) const
{
    return qAbs(pos.x() - nameWidth()) <= kBorderGrip();
}

void WaveformView::wheelEvent(QWheelEvent *event)
{
    const QPoint pos = eventPos(event);
    const int delta = event->angleDelta().y();

    if (delta == 0) {
        return;
    }

    /* Ctrl + колесо - высота лучей, над графиком и над именами. */
    if (event->modifiers() & Qt::ControlModifier) {
        zoomRowsAround(pos.y(), std::pow(1.25, delta / 120.0));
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

    const TimeUs viewEnd = m_axis.end();
    int best = -1;
    int bestDistance = kGrabPx() + 1;

    for (int i = 0; i < 2; i++) {
        if (!m_cursorSet[i] || m_cursor[i] < m_axis.start() || m_cursor[i] > viewEnd) {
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
                const QString device = m_layout.headerNames()[header];

                setGroupCollapsed(device, !m_layout.groupCollapsed(device));
            } else if (event->button() == Qt::RightButton && !m_layout.grouped()) {
                cancelDrags();
                showGroupMenu(header, globalPos);
            }

            return;
        }

        const Qt::KeyboardModifiers mods = event->modifiers();
        const bool left = (event->button() == Qt::LeftButton);

        m_collapseOnRelease = false;

        if (row < 0) {
            m_layout.selectOnly(-1);
        } else if (left && (mods & Qt::ShiftModifier) && m_layout.selected() >= 0) {
            /* Shift: все лучи на экране от выбранного до этого; выбранный остаётся точкой отсчёта. */
            m_layout.selectRange(row);
        } else if (left && (mods & Qt::ControlModifier)) {
            /* Ctrl: луч добавляется к выбранным или уходит из них. */
            m_layout.toggleSelected(row);
        } else if (m_layout.isSelected(row) && m_layout.selectedTraces().size() > 1) {
            /* Нажали на один из нескольких выбранных: их можно тащить вместе. Остальные снимутся, если это был щелчок. */
            m_layout.setCurrent(row);
            m_collapseOnRelease = left;
        } else {
            m_layout.selectOnly(row);
        }

        updateStatus();
        update();

        /* Правая кнопка по пустому месту колонки имён: здесь заводят группу. */
        if (event->button() == Qt::RightButton && row < 0 && pos.y() >= kRuler() && !m_layout.grouped()) {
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
    if (pos.y() < kRuler()) {
        /* Правая кнопка по флажку метки - меню метки, а не курсор. */
        const int flag = (event->button() == Qt::RightButton) ? flagAt(pos) : -1;

        /* Левая кнопка по самому флажку выбирает метку в списке меток; курсор при этом ставится как обычно. */
        if (event->button() == Qt::LeftButton) {
            for (const Flag &f : markFlags()) {
                if (f.plate.contains(pos)) {
                    emit markActivated(f.id);
                    break;
                }
            }
        }

        if (flag >= 0) {
            cancelDrags();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            showMarkMenu(flag, event->globalPosition().toPoint());
#else
            showMarkMenu(flag, event->globalPos());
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
        m_dragStartView = m_axis.start();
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
        setNameWidth(static_cast<int>(std::lround(pos.x() / uiScale())));
        return;
    }

    if (m_selecting) {
        m_selectToX = pos.x();
    }

    /* Луч держат за имя: окно, курсоры и время под указателем не трогаем. */
    if (m_rowDrag >= 0) {
        if (!m_rowDragActive && qAbs(pos.y() - m_rowDragPressY) > kRowDragPx()) {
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
            m_dragStartView = m_axis.start();
        }

        if (m_dragMoved) {
            const int dx = pos.x() - m_dragStartX;

            m_axis.setStart(m_dragStartView - m_axis.pixelsToTime(dx, plotRect().width()));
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
                m_layout.selectOnly(m_rowDrag);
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
        m_layout.selectOnly(rowAt(eventPos(event).y()));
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

int WaveformView::insertionAt(const int y) const
{
    /* Ближайший к указателю промежуток между лучами: верхняя половина луча - перед ним, нижняя - после. */
    const QVector<int> rows = m_layout.dragCandidates(m_rowDrag);

    for (int i = 0; i < rows.size(); i++) {
        if (y < rowTop(rows[i]) + m_layout.rowHeight(m_layout.trace(rows[i])) / 2) {
            return i;
        }
    }

    return rows.size();
}

int WaveformView::insertionY(const int index) const
{
    /* Граница между лучами: верх луча index, а для конца списка - низ последнего. */
    const QVector<int> rows = m_layout.dragCandidates(m_rowDrag);

    if (index < rows.size()) {
        return rowTop(rows[index]);
    }

    return rows.isEmpty() ? kRuler() : rowTop(rows.last()) + m_layout.rowHeight(m_layout.trace(rows.last()));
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

    if (!m_layout.grouped()) {
        const QVector<RowItem> &items = m_layout.rowItems();
        const int header = headerAt(y);
        const int row = rowAt(y);
        const int bottom = kRuler() - m_scroll->value() + m_layout.contentHeight();

        if (header >= 0) {
            m_dropHeader = header;
        } else if (row >= 0) {
            const int top = rowTop(row);
            const int h = m_layout.rowHeight(m_layout.trace(row));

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
    const bool nearEdge = (y < plot.top() + kAutoScrollZone() && m_scroll->value() > m_scroll->minimum())
                          || (y > plot.bottom() - kAutoScrollZone() && m_scroll->value() < m_scroll->maximum());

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
    const int above = plot.top() + kAutoScrollZone() - m_rowDragY;
    const int below = m_rowDragY - (plot.bottom() - kAutoScrollZone());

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
    const QVector<int> rows = (dragged >= 0 && dragged < m_layout.count()) ? m_layout.dragRows(dragged) : QVector<int>();
    const QVector<TraceConfig> before = traceConfigs();

    cancelRowDrag();

    if (!m_layout.dropRows(rows, dragged, header, ref, after, ungroup)) {
        return;
    }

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
    if (!m_layout.grouped()) {
        finishGroupDrop();
        return;
    }

    const QVector<int> rows = m_layout.dragCandidates(m_rowDrag);
    const int dragged = m_rowDrag;
    const int from = rows.indexOf(dragged);
    const int to = m_rowDropIndex;

    cancelRowDrag();

    if (dragged < 0 || dragged >= m_layout.count() || from < 0 || to < 0) {
        return;
    }

    /* Место - среди строк на экране: при группировке это лучи той же группы. */
    if (!m_layout.moveAmong(rows, from, to)) {
        return;
    }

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

    if (event->key() == Qt::Key_Delete && m_layout.selected() >= 0) {
        removeSelected();
        return;
    }

    /* Ctrl+A: выбрать все лучи на экране. */
    if (event->key() == Qt::Key_A && (event->modifiers() & Qt::ControlModifier) && m_layout.count() > 0) {
        m_layout.selectAllShown();
        updateStatus();
        update();
        return;
    }

    const Qt::KeyboardModifiers modifiers = event->modifiers();
    const bool ctrl = modifiers & Qt::ControlModifier;
    const bool shift = modifiers & Qt::ShiftModifier;
    const bool alt = modifiers & Qt::AltModifier;

    /* Ctrl + "+" / "-" - лучи выше / ниже, Ctrl + 0 - обычной высоты. */
    if (ctrl && !alt) {
        const int key = event->key();

        if (key == Qt::Key_Plus || key == Qt::Key_Equal) {
            zoomRowsAround(kRuler(), 1.25);
            return;
        }

        if (key == Qt::Key_Minus) {
            zoomRowsAround(kRuler(), 0.8);
            return;
        }

        if (key == Qt::Key_0) {
            zoomRowsAround(kRuler(), 1.0 / m_rowZoom);
            return;
        }
    }

    /* Стрелки: со Ctrl - к закладке, без него - X1 (с Shift - X2) на соседнюю смену значения выбранного луча. */
    if ((event->key() == Qt::Key_Right || event->key() == Qt::Key_Left) && !alt) {
        const bool forward = event->key() == Qt::Key_Right;

        if (ctrl) {
            gotoMark(forward);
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
        const TimeUs at = m_cursorSet[0] ? m_cursor[0] : (m_hover ? m_hoverTime : m_axis.middle());

        promptPointMark(at);
        return;
    }

    QWidget::keyPressEvent(event);
}

void WaveformView::mouseDoubleClickEvent(QMouseEvent *event)
{
    const QPoint pos = eventPos(event);

    /* Двойной щелчок по шкале - закладка. Первое нажатие поставило туда X1: возвращаем его. */
    if (event->button() == Qt::LeftButton && pos.y() < kRuler() && pos.x() >= nameWidth() && pos.x() <= plotRect().right()) {
        const TimeUs t = xToTime(pos.x());
        const TimeUs at = (event->modifiers() & Qt::AltModifier) ? t : snapToEdge(t);

        m_dragCursor = -1;
        m_dragCursorButton = Qt::NoButton;
        m_cursorSet[0] = m_rulerPressSet;
        m_cursor[0] = m_rulerPressCursor;
        setResizeCursor(false);
        updateStatus();
        update();
        promptPointMark(at);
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

    if (pos.x() < nameWidth() && pos.y() >= kRuler()) {
        const int row = rowAt(pos.y());
        const int header = (row < 0) ? headerAt(pos.y()) : -1;

        if (row >= 0) {
            /* Полный путь: в колонке имя может быть без устройства или укорочено. */
            text = m_layout.trace(row).path;

            if (measure(m_layout.trace(row))) {
                text += QLatin1Char('\n') + measureLine1(m_layout.trace(row)) + QStringLiteral(" (X1 → X2)\n")
                        + measureLine2(m_layout.trace(row)) + QStringLiteral(" между курсорами");
            }
        } else if (header >= 0) {
            text = QStringLiteral("%1\nЩелчок сворачивает или разворачивает группу")
                       .arg(m_layout.headerNames()[header]);

            if (!m_layout.grouped()) {
                text += QStringLiteral("\nПравая кнопка - меню группы; луч можно бросить на заголовок");
            }
        }
    } else if (pos.y() < kRuler()) {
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

void WaveformView::finishSelection(const int x)
{
    const QRect plot = plotRect();
    const int x0 = qBound(plot.left(), qMin(m_selectFromX, x), plot.right() + 1);
    const int x1 = qBound(plot.left(), qMax(m_selectFromX, x), plot.right() + 1);

    m_selecting = false;
    update();

    /* Узкое выделение - скорее дрогнувшая рука: масштаб не трогаем. */
    if (x1 - x0 < kMinSelectPx()) {
        return;
    }

    const TimeUs from = xToTime(x0);

    setView(from, xToTime(x1) - from);

    if (m_hover) {
        m_hoverTime = xToTime(m_hoverX);
    }

    updateStatus();
}

} // namespace um
