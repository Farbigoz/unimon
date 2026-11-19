#include "unimon/core/timebase.h"

#include <QElapsedTimer>

namespace um {

TimeUs monoNowUs()
{
    struct Started {
        QElapsedTimer timer;
        Started() { timer.start(); }
    };

    static const Started started;

    return started.timer.nsecsElapsed() / 1000;
}

} // namespace um
