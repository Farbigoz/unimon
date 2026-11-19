/*
 * Перевод файлов захвата в формат UMREC2 (блоки со сжатием, оглавление).
 *
 * Читает файлы UMREC1 и UMREC2 и пишет один файл UMREC2 тем же путём, что
 * «Сохранить захват» у захвата из нескольких файлов (writeMergedCapture): из
 * одного файла - те же записи с тем же временем, из нескольких
 * последовательных - общий файл на общей оси времени.
 *
 *   umrec_convert old.umrec new.umrec
 *   umrec_convert --codec none old.umrec plain.umrec
 *   umrec_convert run_14.umrec run_15.umrec run_14-15.umrec
 *
 * С ключом --index файлы не переводятся, а индексируются: рядом с каждым
 * появляется <файл>.umidx (см. unimon/io/partindex.h). Один файл части папки
 * архива индексируется вместе с предыдущими частями, у которых индекса нет;
 * несколько файлов - как части одного архива по порядку времени.
 *
 *   umrec_convert --index D:/arch/unimon_2026-11-19_14-00-00.umrec
 *   umrec_convert --index run_14.umrec run_15.umrec
 */

#include "unimon/io/partindex.h"
#include "unimon/io/recorder.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>

#include <cstdio>

namespace {

double megabytes(const qint64 bytes)
{
    return static_cast<double>(bytes) / (1024.0 * 1024.0);
}

QString describe(const QString &path)
{
    um::RecordReader reader;

    if (!reader.open(path)) {
        return QStringLiteral("?");
    }

    if (reader.version() == 1) {
        return QStringLiteral("UMREC1");
    }

    qint64 raw = 0;

    for (const um::RecordBlock &block : reader.blocks()) {
        raw += block.rawBytes;
    }

    return QStringLiteral("UMREC2 %1, %2 blocks, records %3 MB")
        .arg(reader.header().codec == um::RecordCodec::Zlib ? QStringLiteral("zlib") : QStringLiteral("none"))
        .arg(reader.blocks().size())
        .arg(megabytes(raw), 0, 'f', 1);
}

/* --index: индексы файлов (как частей одного архива) и что в них. */
int buildIndexes(const QStringList &paths)
{
    QElapsedTimer timer;
    um::IndexReport report;
    QString error;
    bool ok = false;

    timer.start();

    if (paths.size() == 1) {
        ok = um::ensurePartIndex(paths.first(), QString(), um::PartIndexOptions(), um::IndexProgress(), &report, &error);
    } else {
        QVector<um::CapturePart> parts;

        ok = um::planCaptureFiles(paths, &parts, &error)
             && um::ensurePartIndexes(parts, um::PartIndexOptions(), um::IndexProgress(), &report, &error);
    }

    if (!ok) {
        std::fprintf(stderr, "cannot index: %s\n", qPrintable(error));
        return 1;
    }

    const double seconds = static_cast<double>(timer.elapsed()) / 1000.0;

    for (const QString &path : paths) {
        um::PartIndex index;
        const QString indexPath = um::PartIndex::pathFor(path);

        if (!index.load(indexPath, &error)) {
            std::printf("     %s: no index (%s)\n", qPrintable(path), qPrintable(error));
            continue;
        }

        const double hours = static_cast<double>(index.checkpoints().last().timeUs) / 3600e6;
        const double kb = static_cast<double>(QFileInfo(indexPath).size()) / 1024.0;

        std::printf("index %s: %.1f KB (%.1f KB per hour), %d checkpoints, %d buckets, %d signals%s%s\n",
                    qPrintable(indexPath), kb, hours > 0 ? kb / hours : 0.0, index.checkpoints().size(),
                    index.bucketCount(), index.signalCount(), index.hasPredecessor() ? ", continues " : "",
                    index.hasPredecessor() ? qPrintable(index.predecessor().fileName) : "");
    }

    std::printf("     built %d, already valid %d, skipped %d in %.1f s\n", report.built, report.valid, report.skipped,
                seconds);

    for (const QString &problem : report.problems) {
        std::printf("     skipped: %s\n", qPrintable(problem));
    }

    return 0;
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QStringList args = app.arguments().mid(1);
    um::RecordCodec codec = um::RecordCodec::Zlib;

    if (!args.isEmpty() && args[0] == QLatin1String("--index")) {
        if (args.size() < 2) {
            std::fprintf(stderr, "usage: umrec_convert --index <file.umrec>...\n");
            return 1;
        }

        return buildIndexes(args.mid(1));
    }

    if (args.size() >= 2 && args[0] == QLatin1String("--codec")) {
        if (args[1] == QLatin1String("none")) {
            codec = um::RecordCodec::None;
        } else if (args[1] != QLatin1String("zlib")) {
            std::fprintf(stderr, "unknown codec: %s (zlib or none)\n", qPrintable(args[1]));
            return 1;
        }

        args = args.mid(2);
    }

    if (args.size() < 2) {
        std::fprintf(stderr, "usage: umrec_convert [--codec zlib|none] <in.umrec>... <out.umrec>\n"
                             "       umrec_convert --index <file.umrec>...\n");
        return 1;
    }

    const QString out = args.takeLast();

    for (const QString &in : args) {
        if (QFileInfo(in) == QFileInfo(out)) {
            std::fprintf(stderr, "output must differ from input: %s\n", qPrintable(out));
            return 1;
        }
    }

    QVector<um::CapturePart> parts;
    QString error;
    qint64 inBytes = 0;

    if (!um::planCaptureFiles(args, &parts, &error)) {
        std::fprintf(stderr, "cannot open: %s\n", qPrintable(error));
        return 1;
    }

    for (const um::CapturePart &part : parts) {
        inBytes += QFileInfo(part.path).size();
        std::printf("in   %s: %.1f MB, %s\n", qPrintable(part.path), megabytes(QFileInfo(part.path).size()),
                    qPrintable(describe(part.path)));
    }

    QElapsedTimer timer;

    timer.start();

    if (!um::writeMergedCapture(parts, out, &error, codec)) {
        std::fprintf(stderr, "cannot write %s: %s\n", qPrintable(out), qPrintable(error));
        return 1;
    }

    const double seconds = static_cast<double>(timer.elapsed()) / 1000.0;
    const qint64 outBytes = QFileInfo(out).size();

    std::printf("out  %s: %.1f MB, %s\n", qPrintable(out), megabytes(outBytes), qPrintable(describe(out)));
    std::printf("     %.2f x smaller, %.1f s (%.0f MB/s of input)\n",
                outBytes > 0 ? static_cast<double>(inBytes) / static_cast<double>(outBytes) : 0.0, seconds,
                seconds > 0 ? megabytes(inBytes) / seconds : 0.0);

    return 0;
}
