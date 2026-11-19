/*
 * Замер работы программы на большом захвате.
 *
 * Открывает файл захвата тем же путём, что и программа (Engine::openCapture), и
 * печатает: время открытия, память процесса, сколько отсчётов легло в историю и
 * сколько времени занимает отрисовка графика на разных масштабах - от всего
 * захвата до одной секунды. Захват на несколько часов делает имитатор:
 *
 *   udiag_sim --file big.umrec --hours 4
 *   capture_bench big.umrec
 */

#include "unimon/engine/engine.h"
#include "unimon/app/waveformview.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFileInfo>

#include <algorithm>
#include <cstdio>

#ifdef Q_OS_WIN
#include <windows.h>

#include <psapi.h>
#endif

namespace {

/* Память, выделенная процессу, МБ; 0, если узнать нельзя. */
double privateMb()
{
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS counters = {};

    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
        return static_cast<double>(counters.PagefileUsage) / (1024.0 * 1024.0);
    }
#endif

    return 0.0;
}

/* Медиана и худшее время отрисовки окна start..start+span, мс. */
void paintTimes(um::WaveformView &view, const um::TimeUs start, const um::TimeUs span, const char *what)
{
    QVector<double> ms;

    for (int i = 0; i < 7; i++) {
        /* Сдвиг на долю окна: каждый кадр считается заново, как при прокрутке. */
        view.setView(start + span / 50 * i, span);

        QElapsedTimer timer;

        timer.start();
        view.grab();
        ms.append(static_cast<double>(timer.nsecsElapsed()) / 1e6);
    }

    std::sort(ms.begin(), ms.end());
    std::printf("  %-22s median %7.1f ms   worst %7.1f ms\n", what, ms[ms.size() / 2], ms.last());
    std::fflush(stdout);
}

} // namespace

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    if (argc < 2) {
        std::fprintf(stderr, "usage: capture_bench <file.umrec> [traces]\n");
        return 1;
    }

    const QString path = QString::fromLocal8Bit(argv[1]);
    const int wanted = (argc > 2) ? qMax(1, QByteArray(argv[2]).toInt()) : 40;
    const double before = privateMb();

    um::Engine engine;
    QElapsedTimer timer;
    QString error;

    timer.start();

    if (!engine.openCapture(path, &error)) {
        std::fprintf(stderr, "cannot open: %s\n", qPrintable(error));
        return 1;
    }

    const double openSeconds = static_cast<double>(timer.elapsed()) / 1000.0;
    um::Registry *registry = engine.registry();
    const um::Ingest::Totals totals = engine.ingest()->totals();
    quint64 received = 0;
    quint64 stored = 0;
    quint64 kept = 0;
    int biggest = -1;

    for (int i = 0; i < registry->signalCount(); i++) {
        const um::SignalSeries &series = registry->signal(i).series;

        received += series.received();
        stored += series.stored();
        kept += static_cast<quint64>(series.size());

        if (biggest < 0 || series.size() > registry->signal(biggest).series.size()) {
            biggest = i;
        }
    }

    const double hours = static_cast<double>(registry->now()) / 3600e6;

    std::printf("file      %.1f MB, %.2f h, %llu datagrams\n",
                static_cast<double>(QFileInfo(path).size()) / (1024.0 * 1024.0), hours,
                static_cast<unsigned long long>(totals.datagrams));
    std::printf("open      %.1f s\n", openSeconds);
    std::printf("memory    %.0f MB (before open %.0f MB)\n", privateMb(), before);
    std::printf("signals   %d\n", registry->signalCount());
    std::printf("samples   received %llu, value changes %llu, kept in history %llu\n",
                static_cast<unsigned long long>(received), static_cast<unsigned long long>(stored),
                static_cast<unsigned long long>(kept));

    if (stored > kept) {
        std::printf("          LOST from history: %llu (history budget reached)\n",
                    static_cast<unsigned long long>(stored - kept));
    }

    if (biggest >= 0) {
        const um::SignalInfo &s = registry->signal(biggest);

        std::printf("biggest   %s: %d samples kept of %llu\n", qPrintable(s.path), s.series.size(),
                    static_cast<unsigned long long>(s.series.stored()));
    }

    /* График с первыми wanted сигналами, размером с обычное окно. */
    um::WaveformView view(registry);
    QStringList paths;

    for (int i = 0; i < registry->signalCount() && paths.size() < wanted; i++) {
        paths.append(registry->signal(i).path);
    }

    view.addSignals(paths);
    view.setFollow(false);
    view.resize(1600, 900);

    const um::TimeUs end = registry->now();

    std::printf("paint     %d traces, 1600x900\n", static_cast<int>(paths.size()));
    paintTimes(view, 0, end, "whole capture");
    paintTimes(view, end / 2, qMin<um::TimeUs>(end / 2, 3600000000LL), "1 hour");
    paintTimes(view, end / 2, 60000000, "1 minute");
    paintTimes(view, end / 2, 1000000, "1 second");

    /* То же кривыми: у кривой на каждый столбец пикселей ищутся минимум и максимум. */
    for (int row = 0; row < paths.size(); row++) {
        view.setTraceStyle(row, um::TraceStyle::Analog);
    }

    paintTimes(view, 0, end, "whole capture, curves");

    std::printf("memory    %.0f MB at the end\n", privateMb());

    return 0;
}
