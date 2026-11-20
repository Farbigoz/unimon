/*
 * Замер работы программы на большом захвате.
 *
 * Открывает файл захвата тем же путём, что и программа (Engine::openCapture), и
 * печатает: формат файла и сжатие, время открытия, память процесса, сколько
 * отсчётов легло в историю, сколько времени занимает отрисовка графика на разных
 * масштабах - от всего захвата до одной секунды, во что обходится запись
 * такого потока блоками UMREC2 и индекс файла (.umidx: построение, размер,
 * проверка контрольной точки), чтение по участкам (ArchiveReader: открытие по
 * индексу, сводка за весь период, участки по минуте, 10 минут и часу в середине,
 * переходы Player), большой архив на графике (ArchiveView: открытие по индексу,
 * отрисовка по сводке, загрузка подробного участка при приближении и его
 * отрисовка). Захват на несколько часов делает имитатор:
 *
 *   udiag_sim --file big.umrec --hours 4
 *   capture_bench big.umrec
 */

#include "unimon/app/archiveview.h"
#include "unimon/engine/engine.h"
#include "unimon/engine/player.h"
#include "unimon/app/waveformview.h"
#include "unimon/io/archivereader.h"
#include "unimon/io/partindex.h"
#include "unimon/io/recorder.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QIODevice>
#include <QTemporaryDir>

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

/*
 * Формат файла: версия, сжатие, блоки и во сколько раз файл меньше записей.
 * И сколько занимает само чтение записей (с распаковкой) - без разбора.
 */
void printFormat(const QString &path)
{
    um::RecordReader reader;
    um::Datagram d;
    QElapsedTimer timer;

    timer.start();

    if (!reader.open(path)) {
        return;
    }

    while (reader.next(d)) {
    }

    const double readSeconds = static_cast<double>(timer.nsecsElapsed()) / 1e9;

    if (reader.version() == 1) {
        std::printf("format    UMREC1, no blocks, no compression; reading records %.2f s\n", readSeconds);
        return;
    }

    qint64 raw = 0;

    for (const um::RecordBlock &block : reader.blocks()) {
        raw += block.rawBytes;
    }

    const qint64 size = QFileInfo(path).size();

    std::printf("format    UMREC2 %s, %d blocks (%s), records %.1f MB -> file %.1f MB, %.2f x; reading records %.2f s\n",
                reader.header().codec == um::RecordCodec::Zlib ? "zlib" : "none", reader.blocks().size(),
                reader.hasIndex() ? "index" : "no index, scanned", static_cast<double>(raw) / (1024.0 * 1024.0),
                static_cast<double>(size) / (1024.0 * 1024.0),
                size > 0 ? static_cast<double>(raw) / static_cast<double>(size) : 0.0, readSeconds);
}

/* Устройство, которое всё принимает и ничего не хранит: для замера записи без диска. */
class NullDevice : public QIODevice
{
protected:
    qint64 readData(char *, qint64) override { return -1; }
    qint64 writeData(const char *, const qint64 size) override { return size; }
};

/*
 * Во что обходится запись потока файла блоками UMREC2 (zlib, уровень 1): столько
 * же времени поток ввода-вывода тратит на запись. Чтение файла в замер не входит.
 */
void writeCost(const QString &path)
{
    constexpr int kChunk = 20000;

    um::RecordReader reader;
    NullDevice device;
    um::RecordWriter writer;
    QVector<um::Datagram> chunk;
    um::Datagram d;
    qint64 ns = 0;
    qint64 worstBlockNs = 0;
    qint64 raw = 0;

    if (!reader.open(path) || !device.open(QIODevice::WriteOnly)) {
        return;
    }

    writer.begin(&device, 0, 0);
    chunk.reserve(kChunk);

    for (bool more = true; more;) {
        chunk.clear();

        while (chunk.size() < kChunk && (more = reader.next(d))) {
            chunk.append(d);
        }

        for (const um::Datagram &item : chunk) {
            const int blocks = writer.blocks().size();
            QElapsedTimer timer;

            timer.start();
            writer.append(item);

            const qint64 spent = timer.nsecsElapsed();

            ns += spent;

            if (writer.blocks().size() != blocks) {
                worstBlockNs = qMax(worstBlockNs, spent);
            }
        }
    }

    writer.finish();

    for (const um::RecordBlock &block : writer.blocks()) {
        raw += block.rawBytes;
    }

    const double seconds = static_cast<double>(ns) / 1e9;

    std::printf("write     UMREC2 zlib-1: %.2f s for %.1f MB of records (%.0f MB/s), %d blocks, worst block %.1f ms\n",
                seconds, static_cast<double>(raw) / (1024.0 * 1024.0),
                seconds > 0 ? static_cast<double>(raw) / (1024.0 * 1024.0) / seconds : 0.0, writer.blocks().size(),
                static_cast<double>(worstBlockNs) / 1e6);
}

/*
 * Индекс файла (.umidx, во временной папке): время построения и размер на час
 * захвата. И проверка: состояние средней контрольной точки плюс разбор файла с
 * её блока до конца дают то же, что разбор файла целиком (full).
 */
void indexCost(const QString &path, um::Registry *full)
{
    QTemporaryDir dir;
    const QString indexPath = dir.filePath(QStringLiteral("bench.umidx"));
    QElapsedTimer timer;
    QString error;

    timer.start();

    if (!um::buildPartIndex(path, nullptr, 0, um::PartIndexOptions(), indexPath, um::IndexProgress(), &error)) {
        std::printf("index     not built: %s\n", qPrintable(error));
        return;
    }

    const double buildSeconds = static_cast<double>(timer.nsecsElapsed()) / 1e9;
    um::PartIndex index;

    timer.restart();

    if (!index.load(indexPath, &error)) {
        std::printf("index     not loaded: %s\n", qPrintable(error));
        return;
    }

    const double loadMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    const double hours = qMax(1e-9, static_cast<double>(full->now()) / 3600e6);
    const double kb = static_cast<double>(QFileInfo(indexPath).size()) / 1024.0;

    std::printf("index     %.1f KB (%.1f KB per hour), %d checkpoints, %d buckets; build %.2f s (%.2f s per hour), "
                "load %.1f ms\n",
                kb, kb / hours, index.checkpoints().size(), index.bucketCount(), buildSeconds, buildSeconds / hours,
                loadMs);

    const int middle = index.checkpoints().size() / 2;
    um::Registry registry;
    um::Ingest ingest(&registry);
    um::RecordHeader header;

    um::RecordReader::readHeader(path, &header);

    um::CapturePart part;

    part.path = path;
    part.startWallMs = header.startWallMs;
    part.startMonoUs = header.startMonoUs;

    timer.restart();
    index.restore(middle, &registry, &ingest);

    const double restoreMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;

    timer.restart();
    ingest.setOrigin(part.startMonoUs);
    um::feedPartBlocks(part, part.startMonoUs, index.checkpoints()[middle].block, &ingest);

    const double decodeSeconds = static_cast<double>(timer.nsecsElapsed()) / 1e9;
    int differ = 0;

    if (registry.signalCount() != full->signalCount() || registry.deviceCount() != full->deviceCount()) {
        differ = -1;
    } else {
        for (int i = 0; i < full->signalCount(); i++) {
            differ += (registry.signal(i).series.tail() != full->signal(i).series.tail()) ? 1 : 0;
        }

        for (int i = 0; i < full->deviceCount(); i++) {
            const um::DeviceInfo &a = registry.device(i);
            const um::DeviceInfo &b = full->device(i);

            differ += (a.stats != b.stats || a.clock.saveState() != b.clock.saveState()) ? 1 : 0;
        }
    }

    std::printf("restore   checkpoint %d of %d at %.0f s: restore %.1f ms, decode to end %.2f s; same as full decode: %s\n",
                middle, index.checkpoints().size(), static_cast<double>(index.checkpoints()[middle].timeUs) / 1e6,
                restoreMs, decodeSeconds,
                differ == 0 ? "yes" : qPrintable(QStringLiteral("NO (%1 differ)").arg(differ)));
}

/* Участок совпадает с разбором целиком на [from, to): сколько сигналов расходятся (сигналы со сменой вида не считаются). */
int windowDiffers(const um::Registry &full, const um::Registry &got, const um::TimeUs from, const um::TimeUs to)
{
    int differ = 0;

    for (int i = 0; i < full.signalCount(); i++) {
        const um::SignalInfo &a = full.signal(i);
        const int id = got.findSignal(a.path);
        QVector<QPair<um::TimeUs, qint64>> x;
        QVector<QPair<um::TimeUs, qint64>> y;

        const auto collect = [from, to](const um::SignalSeries &s, QVector<QPair<um::TimeUs, qint64>> &out) {
            int before = -1;

            for (int k = 0; k < s.size() && s.pcAt(k) < to; k++) {
                if (s.pcAt(k) < from) {
                    before = k;
                } else {
                    out.append({s.pcAt(k), s.valueAt(k)});
                }
            }

            if (before >= 0) {
                out.prepend({s.pcAt(before), s.valueAt(before)});
            }
        };

        collect(a.series, x);

        if (id >= 0 && got.signal(id).kind != a.kind) {
            continue;
        }

        if (id >= 0) {
            collect(got.signal(id).series, y);
        }

        differ += (x != y) ? 1 : 0;
    }

    return differ;
}

/*
 * Чтение по участкам (ArchiveReader). Индекс строится рядом с файлом, если его
 * там нет (первое открытие), дальше открытие - по готовому индексу. Сводка за
 * весь период по всем сигналам, подробные участки в середине: время, сколько
 * разобрано, память и сверка с разбором целиком (full). И переходы Player по
 * участкам.
 */
void readerCost(const QString &path, const um::Registry *full)
{
    QElapsedTimer timer;
    QString error;

    {
        um::ArchiveReader first;

        timer.start();

        if (!first.open(QStringList{path}, um::ArchiveOptions(), um::IndexProgress(), &error)) {
            std::printf("reader    not opened: %s\n", qPrintable(error));
            return;
        }

        std::printf("reader    first open %.2f s (index: %d valid, %d built)\n",
                    static_cast<double>(timer.nsecsElapsed()) / 1e9, first.indexReport().valid, first.indexReport().built);
    }

    um::ArchiveReader reader;

    timer.restart();
    reader.open(QStringList{path}, um::ArchiveOptions(), um::IndexProgress(), &error);

    const double openMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    const um::TimeUs duration = reader.durationUs();

    std::printf("reader    open with index %.1f ms: %d parts, %d devices, %d signals, %.2f h; summary in memory by %.0f s\n",
                openMs, reader.parts().size(), reader.deviceCount(), reader.signalCount(),
                static_cast<double>(duration) / 3600e6, static_cast<double>(reader.overviewBucketUs()) / 1e6);

    /* Сводка за весь период. */
    quint64 changes = 0;
    quint64 stored = 0;

    timer.restart();

    for (int i = 0; i < reader.signalCount(); i++) {
        changes += um::ArchiveReader::merge(reader.signalSummary(i, 0, duration + 1, reader.overviewBucketUs())).changes;
    }

    const double byBucketMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;

    timer.restart();

    for (int i = 0; i < reader.signalCount(); i++) {
        reader.signalSummary(i, 0, duration + 1, 600000000);
    }

    const double by10Ms = static_cast<double>(timer.nsecsElapsed()) / 1e6;

    timer.restart();

    for (int i = 0; i < reader.signalCount(); i++) {
        reader.signalTotal(i, duration / 7, duration - duration / 9);
    }

    const double totalMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;

    for (int i = 0; i < full->signalCount(); i++) {
        stored += full->signal(i).series.stored();
    }

    std::printf("summary   whole period, all signals: by %.0f s %.1f ms, by 10 min %.1f ms, totals of an odd period %.1f ms; "
                "changes %llu (full decode %llu)\n",
                static_cast<double>(reader.overviewBucketUs()) / 1e6, byBucketMs, by10Ms, totalMs,
                static_cast<unsigned long long>(changes), static_cast<unsigned long long>(stored));

    /* Подробные участки в середине. */
    for (const um::TimeUs length : {um::TimeUs(60000000), um::TimeUs(600000000), um::TimeUs(3600000000)}) {
        const um::TimeUs from = qMax<um::TimeUs>(0, duration / 2 - length / 2);
        const double before = privateMb();

        timer.restart();

        const std::unique_ptr<um::ArchiveWindow> window = reader.loadWindow(from, from + length, &error);
        const double ms = static_cast<double>(timer.nsecsElapsed()) / 1e6;

        if (!window) {
            std::printf("window    not loaded: %s\n", qPrintable(error));
            continue;
        }

        quint64 samples = 0;

        for (int i = 0; i < window->registry().signalCount(); i++) {
            samples += static_cast<quint64>(window->registry().signal(i).series.size());
        }

        const int differ = windowDiffers(*full, window->registry(), from, from + length);

        std::printf("window    %4.0f min in the middle: %.1f ms, decoded %.1f MB of records from %.0f s before, %llu samples, "
                    "memory +%.0f MB; same as full decode: %s\n",
                    static_cast<double>(length) / 60e6, ms, static_cast<double>(window->decodedBytes()) / (1024.0 * 1024.0),
                    static_cast<double>(from - window->decodeStartUs()) / 1e6, static_cast<unsigned long long>(samples),
                    privateMb() - before, differ == 0 ? "yes" : qPrintable(QStringLiteral("NO (%1 signals differ)").arg(differ)));
    }

    /* Player по участкам: открытие и переходы вразброс. */
    um::Player player;
    QVector<double> seeks;

    player.setArchiveMode(um::Player::ArchiveMode::ByParts);
    timer.restart();

    if (!player.open(path, &error)) {
        std::printf("player    not opened: %s\n", qPrintable(error));
        return;
    }

    const double playerOpenMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    um::TimeUs t = 0;

    for (int i = 0; i < 20; i++) {
        t = (t + duration / 3 + 7777777) % qMax<um::TimeUs>(1, duration);
        timer.restart();
        player.seek(t);
        seeks.append(static_cast<double>(timer.nsecsElapsed()) / 1e6);
    }

    std::sort(seeks.begin(), seeks.end());
    std::printf("player    by parts: open %.1f ms, seek anywhere median %.1f ms, worst %.1f ms\n", playerOpenMs,
                seeks[seeks.size() / 2], seeks.last());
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

/*
 * Большой архив на графике, как в окне unimon: открытие по участкам (индексы уже
 * есть), отрисовка всего периода и часа по сводке, приближение до минуты и до
 * 10 минут в разных местах - время до готового участка (он грузится в фоне) и
 * отрисовка в нём.
 */
void archiveViewCost(const QString &path, const int wanted)
{
    um::Engine engine;
    QElapsedTimer timer;
    QString error;

    timer.start();

    if (!engine.openArchive(QStringList{path}, um::ArchiveOptions(), um::IndexProgress(), &error)) {
        std::printf("archive view: cannot open by parts: %s\n", qPrintable(error));
        return;
    }

    const double openMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    um::ArchiveView archive;
    um::WaveformView view(engine.registry());
    um::Registry *registry = engine.registry();
    QStringList paths;

    archive.setReader(engine.archive());
    view.setArchive(&archive);

    for (int i = 0; i < registry->signalCount() && paths.size() < wanted; i++) {
        paths.append(registry->signal(i).path);
    }

    view.addSignals(paths);
    view.setFollow(false);
    view.resize(1600, 900);

    const um::TimeUs end = registry->now();

    std::printf("archive view (by parts, %d traces): open %.1f ms, summary bucket in memory %lld s\n",
                static_cast<int>(paths.size()), openMs, static_cast<long long>(engine.archive()->overviewBucketUs() / 1000000));
    paintTimes(view, 0, end, "whole, summary");
    paintTimes(view, end / 2, qMin<um::TimeUs>(end / 2, 3600000000LL), "1 hour, summary");

    /* Время до готового участка: кадр просит участок, дальше - цикл событий, пока он грузится. */
    const auto loadTimes = [&](const um::TimeUs span, const char *what) {
        QVector<double> ms;

        for (int k = 1; k <= 5; k++) {
            QElapsedTimer t;
            QEventLoop loop;

            view.setView(end * k / 6, span);
            t.start();
            view.grab();

            if (archive.isLoading()) {
                QObject::connect(&archive, &um::ArchiveView::loadingChanged, &loop, &QEventLoop::quit);
                loop.exec();
            }

            ms.append(static_cast<double>(t.nsecsElapsed()) / 1e6);
        }

        std::sort(ms.begin(), ms.end());
        std::printf("  %-22s median %7.1f ms   worst %7.1f ms\n", what, ms[ms.size() / 2], ms.last());
        std::fflush(stdout);
    };

    loadTimes(60000000, "zoom 1 min: load");
    paintTimes(view, view.viewStart(), 60000000, "1 minute, detail");
    loadTimes(600000000, "zoom 10 min: load");
    paintTimes(view, view.viewStart(), 600000000, "10 minutes, detail");
    std::printf("  window %.0f s, memory %.0f MB\n",
                archive.window() ? static_cast<double>(archive.window()->toUs() - archive.window()->fromUs()) / 1e6 : 0.0,
                privateMb());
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

    printFormat(path);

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
    std::printf("open      %.2f s\n", openSeconds);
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

    writeCost(path);
    indexCost(path, registry);
    readerCost(path, registry);
    archiveViewCost(path, wanted);

    return 0;
}
