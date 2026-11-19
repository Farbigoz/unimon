#include "unimon/app/icons.h"

#include <QPainter>
#include <QPainterPath>
#include <QPixmap>

namespace um {

namespace {

/* Рисунок задан в поле 24 x 24. */
void draw(QPainter &p, const Icon which, const QColor &line, const bool enabled)
{
    const QColor green = enabled ? QColor(0x2e, 0xa0, 0x43) : line;
    const QColor red = enabled ? QColor(0xd6, 0x45, 0x3d) : line;
    QPen pen(line, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);

    p.setPen(pen);
    p.setBrush(Qt::NoBrush);

    switch (which) {
    case Icon::Start: {
        QPainterPath path;

        path.moveTo(7, 4.5);
        path.lineTo(19, 12);
        path.lineTo(7, 19.5);
        path.closeSubpath();
        p.setPen(QPen(green, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(green);
        p.drawPath(path);
        break;
    }
    case Icon::Stop:
        p.setPen(Qt::NoPen);
        p.setBrush(red);
        p.drawRoundedRect(QRectF(5.5, 5.5, 13, 13), 2, 2);
        break;
    case Icon::Open: {
        QPainterPath path;

        path.moveTo(3.5, 18.5);
        path.lineTo(3.5, 6);
        path.lineTo(9.5, 6);
        path.lineTo(11.5, 8.5);
        path.lineTo(19, 8.5);
        path.lineTo(19, 11);
        p.drawPath(path);

        QPainterPath front;

        front.moveTo(3.5, 18.5);
        front.lineTo(6.5, 11);
        front.lineTo(21.5, 11);
        front.lineTo(18.5, 18.5);
        front.closeSubpath();
        p.drawPath(front);
        break;
    }
    case Icon::Save: {
        QPainterPath path;

        path.moveTo(4.5, 4.5);
        path.lineTo(16.5, 4.5);
        path.lineTo(19.5, 7.5);
        path.lineTo(19.5, 19.5);
        path.lineTo(4.5, 19.5);
        path.closeSubpath();
        p.drawPath(path);
        p.drawRect(QRectF(8, 4.5, 7, 4.5));
        p.drawRect(QRectF(7.5, 13, 9, 6.5));
        break;
    }
    case Icon::Clear:
        p.drawLine(QPointF(4.5, 7), QPointF(19.5, 7));
        p.drawLine(QPointF(9.5, 7), QPointF(10, 4.5));
        p.drawLine(QPointF(10, 4.5), QPointF(14, 4.5));
        p.drawLine(QPointF(14, 4.5), QPointF(14.5, 7));
        p.drawLine(QPointF(6.5, 7), QPointF(7.5, 19.5));
        p.drawLine(QPointF(7.5, 19.5), QPointF(16.5, 19.5));
        p.drawLine(QPointF(16.5, 19.5), QPointF(17.5, 7));
        p.drawLine(QPointF(10.5, 10.5), QPointF(10.5, 16));
        p.drawLine(QPointF(13.5, 10.5), QPointF(13.5, 16));
        break;
    case Icon::AddPlot:
        p.setPen(QPen(line, 2.2, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(12, 5), QPointF(12, 19));
        p.drawLine(QPointF(5, 12), QPointF(19, 12));
        break;
    case Icon::Follow:
        /* Стрелка, упирающаяся в правый край. */
        p.drawLine(QPointF(4, 12), QPointF(15.5, 12));
        p.drawLine(QPointF(11, 7.5), QPointF(15.5, 12));
        p.drawLine(QPointF(11, 16.5), QPointF(15.5, 12));
        p.setPen(QPen(line, 2.2, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(19.5, 5), QPointF(19.5, 19));
        break;
    case Icon::ZoomIn:
    case Icon::ZoomOut:
        p.drawEllipse(QPointF(10.5, 10.5), 6, 6);
        p.setPen(QPen(line, 2.4, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(15, 15), QPointF(20, 20));
        p.setPen(pen);
        p.drawLine(QPointF(7.5, 10.5), QPointF(13.5, 10.5));

        if (which == Icon::ZoomIn) {
            p.drawLine(QPointF(10.5, 7.5), QPointF(10.5, 13.5));
        }

        break;
    case Icon::Fit:
        /* Двойная стрелка между двумя краями. */
        p.drawLine(QPointF(3.5, 5), QPointF(3.5, 19));
        p.drawLine(QPointF(20.5, 5), QPointF(20.5, 19));
        p.drawLine(QPointF(7, 12), QPointF(17, 12));
        p.drawLine(QPointF(7, 12), QPointF(10, 9));
        p.drawLine(QPointF(7, 12), QPointF(10, 15));
        p.drawLine(QPointF(17, 12), QPointF(14, 9));
        p.drawLine(QPointF(17, 12), QPointF(14, 15));
        break;
    case Icon::ClearCursors:
        /* Две линии курсоров, перечёркнутые накрест. */
        p.drawLine(QPointF(8, 4), QPointF(8, 20));
        p.drawLine(QPointF(16, 4), QPointF(16, 20));
        p.setPen(QPen(red, 2.0, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(4.5, 7.5), QPointF(19.5, 16.5));
        p.drawLine(QPointF(4.5, 16.5), QPointF(19.5, 7.5));
        break;
    case Icon::Group:
        /* Две группы: строка-заголовок и под ней с отступом строки лучей. */
        p.drawLine(QPointF(4, 5), QPointF(20, 5));
        p.drawLine(QPointF(9, 9), QPointF(20, 9));
        p.drawLine(QPointF(4, 14), QPointF(20, 14));
        p.drawLine(QPointF(9, 18), QPointF(20, 18));
        p.drawLine(QPointF(5.5, 7.5), QPointF(5.5, 9));
        p.drawLine(QPointF(5.5, 9), QPointF(6.5, 9));
        p.drawLine(QPointF(5.5, 16.5), QPointF(5.5, 18));
        p.drawLine(QPointF(5.5, 18), QPointF(6.5, 18));
        break;
    }
}

QPixmap render(const Icon which, const int size, const QColor &line, const bool enabled)
{
    QPixmap pixmap(size, size);

    pixmap.fill(Qt::transparent);

    QPainter p(&pixmap);

    p.setRenderHint(QPainter::Antialiasing, true);
    p.scale(size / 24.0, size / 24.0);
    draw(p, which, line, enabled);

    return pixmap;
}

} // namespace

QIcon icon(const Icon which, const QPalette &palette)
{
    const QColor normal = palette.color(QPalette::Active, QPalette::ButtonText);
    const QColor disabled = palette.color(QPalette::Disabled, QPalette::ButtonText);
    QIcon result;

    /* Несколько размеров: Qt берёт ближайший под размер кнопки и масштаб экрана. */
    for (const int size : {16, 20, 24, 32, 48, 64}) {
        result.addPixmap(render(which, size, normal, true), QIcon::Normal);
        result.addPixmap(render(which, size, disabled, false), QIcon::Disabled);
    }

    return result;
}

} // namespace um
