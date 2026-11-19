/*
 * Сервер MCP без окна: открывает файл захвата и даёт агенту те же инструменты,
 * что и сервер внутри unimon ("Агент -> Сервер MCP для агента").
 *
 *   unimon_mcp capture.umrec [--port 8765]
 *   unimon_mcp run_14-00.umrec run_15-00.umrec run_16-00.umrec [--port 8765]
 *   unimon_mcp D:/arch [--prefix stand2] [--port 8765]
 *   unimon_mcp --by-parts run_*.umrec
 *
 * Несколько файлов - последовательные части одного захвата (архив, нарезанный по
 * времени): они открываются одним захватом на общей оси, как в unimon
 * (Engine::openCaptures).
 *
 * Большой архив (папка архива, --by-parts или файлы больше 256 МБ вместе)
 * открывается по участкам (Engine::openArchive): разбираются только индексы
 * частей (недостающие строятся), агент получает обзор всего периода
 * (archive_overview), сводку за любой период (archive_summary) и грузит
 * подробный участок под запрос (load_window, не длиннее --max-window минут).
 *
 * Нужен там, где окно не запускают: на машине без экрана, в автоматической
 * проверке, для разбора захвата без участия человека. Метки агент пишет в файл
 * меток рядом с захватом (у захвата из нескольких файлов - рядом с тем файлом, в
 * который метка попадает) - unimon покажет их, когда этот захват откроют.
 * Инструмент show здесь ничего не делает: показывать некому.
 */

#include "unimon/engine/engine.h"
#include "unimon/engine/player.h"
#include "unimon/agent/query.h"
#include "unimon/agent/mcpserver.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFileInfo>

#include <cstdio>

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCommandLineParser parser;

    parser.setApplicationDescription(QStringLiteral("MCP server for a unimon capture file"));
    parser.addHelpOption();
    parser.addPositionalArgument(QStringLiteral("capture"),
                                 QStringLiteral("Capture file (.umrec); several files - consecutive parts of one capture."),
                                 QStringLiteral("capture..."));
    parser.addOption({QStringLiteral("port"), QStringLiteral("TCP port on 127.0.0.1."), QStringLiteral("port"),
                      QStringLiteral("8765")});
    parser.addOption({QStringLiteral("by-parts"),
                      QStringLiteral("Open a large archive by parts: indexes only, detailed windows on request.")});
    parser.addOption({QStringLiteral("prefix"), QStringLiteral("Archive folder: only parts with this prefix."),
                      QStringLiteral("prefix")});
    parser.addOption({QStringLiteral("max-window"), QStringLiteral("By parts: longest window for load_window, minutes."),
                      QStringLiteral("minutes"), QStringLiteral("60")});
    parser.process(app);

    QStringList files = parser.positionalArguments();
    bool byParts = parser.isSet(QStringLiteral("by-parts"));

    if (files.isEmpty()) {
        std::fprintf(stderr, "usage: unimon_mcp <capture.umrec>... | <archive folder> [--by-parts] [--port N]\n");
        return 1;
    }

    /* Папка архива - все её части, по участкам. */
    if (files.size() == 1 && QFileInfo(files.first()).isDir()) {
        const QString folder = files.first();

        files = um::archiveParts(folder, parser.value(QStringLiteral("prefix")));
        byParts = true;

        if (files.isEmpty()) {
            std::fprintf(stderr, "no archive parts in %s\n", qPrintable(folder));
            return 1;
        }
    }

    qint64 bytes = 0;

    for (const QString &file : qAsConst(files)) {
        bytes += QFileInfo(file).size();
    }

    byParts = byParts || bytes > um::Player::kWholeLimitBytes;

    const int port = parser.value(QStringLiteral("port")).toInt();

    if (port < 0 || port > 65535) {
        std::fprintf(stderr, "bad port\n");
        return 1;
    }

    um::Engine engine;
    QString error;
    int shown = -1;
    const auto progress = [&shown](const qint64 done, const qint64 total) {
        const int percent = total > 0 ? static_cast<int>(done * 100 / total) : 100;

        if (percent / 10 != shown / 10) {
            shown = percent;
            std::printf("indexing %d%%\n", percent);
            std::fflush(stdout);
        }

        return true;
    };

    if (byParts ? !engine.openArchive(files, um::ArchiveOptions(), progress, &error) : !engine.openCaptures(files, &error)) {
        std::fprintf(stderr, "cannot open capture: %s\n", qPrintable(error));
        return 1;
    }

    um::CaptureQuery query(engine.registry(), engine.marks());

    if (byParts) {
        query.setArchive(engine.archive(), true);
        query.setWindowLimitUs(qMax(1, parser.value(QStringLiteral("max-window")).toInt()) * um::TimeUs(60000000));
    }
    QVector<um::CaptureQuery::File> parts;

    for (const um::CapturePart &part : engine.captureParts()) {
        parts.append({part.path, part.offsetUs, part.endUs(), part.damaged});
    }

    query.setFiles(parts);
    um::McpServer server(&query);

    if (!server.listen(static_cast<quint16>(port), &error)) {
        std::fprintf(stderr, "cannot listen on port %d: %s\n", port, qPrintable(error));
        return 1;
    }

    QObject::connect(&server, &um::McpServer::requestHandled, [](const QString &tool) {
        if (!tool.isEmpty()) {
            std::printf("%s\n", qPrintable(tool));
            std::fflush(stdout);
        }
    });

    if (byParts) {
        std::printf("serving archive of %d parts (%s ... %s) by parts on http://127.0.0.1:%d/mcp\n",
                    engine.captureFiles().size(), qPrintable(engine.captureFiles().first()),
                    qPrintable(engine.captureFiles().last()), server.port());
    } else {
        std::printf("serving %s on http://127.0.0.1:%d/mcp\n", qPrintable(engine.captureFiles().join(QStringLiteral(" + "))),
                    server.port());
    }

    if (!engine.captureNote().isEmpty()) {
        std::printf("note: %s\n", qPrintable(engine.captureNote()));
    }

    std::fflush(stdout);

    return QCoreApplication::exec();
}
