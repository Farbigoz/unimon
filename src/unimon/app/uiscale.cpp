#include "unimon/app/uiscale.h"

#include <QGuiApplication>
#include <QScreen>

#include <cmath>

namespace um {

double uiScale()
{
    /* DPI шрифтов у Qt 5 общий для всех экранов и не меняется за сеанс: считаем один раз. */
    static double scale = 0.0;

    if (scale > 0.0) {
        return scale;
    }

    const QScreen *screen = QGuiApplication::primaryScreen();

    if (screen == nullptr) {
        return 1.0;
    }

    scale = qBound(1.0, screen->logicalDotsPerInchY() / 96.0, 4.0);

    return scale;
}

int uiPx(const int px)
{
    return static_cast<int>(std::lround(px * uiScale()));
}

} // namespace um
