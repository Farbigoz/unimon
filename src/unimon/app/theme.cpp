#include "unimon/app/theme.h"

#include <QApplication>
#include <QColor>
#include <QProxyStyle>
#include <QStyleOption>
#include <QToolTip>

namespace um {

namespace {

/* Недоступные элементы: приглушённые тем же способом в обеих темах. */
void setDisabled(QPalette &p, const QColor &color)
{
    p.setColor(QPalette::Disabled, QPalette::WindowText, color);
    p.setColor(QPalette::Disabled, QPalette::Text, color);
    p.setColor(QPalette::Disabled, QPalette::ButtonText, color);
    p.setColor(QPalette::Disabled, QPalette::HighlightedText, color);
}

/*
 * Fusion рисует рамку флажка цветом "фон окна, темнее на 40%": на тёмном окне
 * она сливается с полем и пустой флажок не виден. Для тёмной палитры рамке на
 * время рисования подставляется светлый "фон окна".
 */
class ThemeStyle : public QProxyStyle
{
public:
    ThemeStyle() : QProxyStyle(QStringLiteral("Fusion")) {}

    void drawPrimitive(const PrimitiveElement element, const QStyleOption *option, QPainter *painter,
                       const QWidget *widget) const override
    {
        const bool indicator = element == PE_IndicatorCheckBox || element == PE_IndicatorItemViewItemCheck
                               || element == PE_IndicatorRadioButton;

        if (!indicator || option->palette.color(QPalette::Window).lightness() >= 128) {
            QProxyStyle::drawPrimitive(element, option, painter, widget);

            return;
        }

        /* Параметры приходят константными, но остаются на стеке вызывающего: палитру возвращаем сразу. */
        auto *editable = const_cast<QStyleOption *>(option);
        const QPalette saved = option->palette;

        editable->palette.setColor(QPalette::Window, QColor(150, 150, 156));
        QProxyStyle::drawPrimitive(element, option, painter, widget);
        editable->palette = saved;
    }
};

} // namespace

QPalette themePalette(const bool dark)
{
    /*
     * Палитры заданы явно, а не взяты у стиля: в Qt 6 палитра Fusion следует
     * за системной темой, и результат зависел бы от настроек Windows.
     */
    QPalette p;

    if (dark) {
        p.setColor(QPalette::Window, QColor(45, 45, 48));
        p.setColor(QPalette::WindowText, QColor(225, 225, 225));
        p.setColor(QPalette::Base, QColor(30, 30, 32));
        p.setColor(QPalette::AlternateBase, QColor(40, 40, 43));
        p.setColor(QPalette::Text, QColor(225, 225, 225));
        p.setColor(QPalette::Button, QColor(58, 58, 62));
        p.setColor(QPalette::ButtonText, QColor(225, 225, 225));
        p.setColor(QPalette::BrightText, QColor(255, 90, 90));
        p.setColor(QPalette::Light, QColor(80, 80, 85));
        p.setColor(QPalette::Midlight, QColor(68, 68, 72));
        p.setColor(QPalette::Mid, QColor(40, 40, 43));
        p.setColor(QPalette::Dark, QColor(25, 25, 27));
        p.setColor(QPalette::Shadow, QColor(10, 10, 10));
        p.setColor(QPalette::Highlight, QColor(42, 110, 190));
        p.setColor(QPalette::HighlightedText, QColor(255, 255, 255));
        p.setColor(QPalette::Link, QColor(95, 170, 255));
        p.setColor(QPalette::LinkVisited, QColor(180, 140, 255));
        p.setColor(QPalette::ToolTipBase, QColor(62, 62, 66));
        p.setColor(QPalette::ToolTipText, QColor(235, 235, 235));
        p.setColor(QPalette::PlaceholderText, QColor(140, 140, 145));
        setDisabled(p, QColor(130, 130, 135));
    } else {
        p.setColor(QPalette::Window, QColor(240, 240, 240));
        p.setColor(QPalette::WindowText, QColor(20, 20, 20));
        p.setColor(QPalette::Base, QColor(255, 255, 255));
        p.setColor(QPalette::AlternateBase, QColor(244, 246, 249));
        p.setColor(QPalette::Text, QColor(20, 20, 20));
        p.setColor(QPalette::Button, QColor(240, 240, 240));
        p.setColor(QPalette::ButtonText, QColor(20, 20, 20));
        p.setColor(QPalette::BrightText, QColor(255, 255, 255));
        p.setColor(QPalette::Light, QColor(255, 255, 255));
        p.setColor(QPalette::Midlight, QColor(227, 227, 227));
        p.setColor(QPalette::Mid, QColor(160, 160, 160));
        p.setColor(QPalette::Dark, QColor(160, 160, 160));
        p.setColor(QPalette::Shadow, QColor(105, 105, 105));
        p.setColor(QPalette::Highlight, QColor(48, 140, 198));
        p.setColor(QPalette::HighlightedText, QColor(255, 255, 255));
        p.setColor(QPalette::Link, QColor(0, 90, 190));
        p.setColor(QPalette::LinkVisited, QColor(100, 50, 160));
        p.setColor(QPalette::ToolTipBase, QColor(255, 255, 225));
        p.setColor(QPalette::ToolTipText, QColor(20, 20, 20));
        p.setColor(QPalette::PlaceholderText, QColor(120, 120, 120));
        setDisabled(p, QColor(130, 130, 130));
    }

    return p;
}

void applyTheme(const bool dark)
{
    if (!dynamic_cast<ThemeStyle *>(QApplication::style())) {
        QApplication::setStyle(new ThemeStyle);
    }

    const QPalette p = themePalette(dark);

    QApplication::setPalette(p);

    /* У подсказки палитра своя: без этого она остаётся прежней. */
    QToolTip::setPalette(p);
}

} // namespace um
