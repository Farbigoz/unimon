/*
 * Сервер MCP без окна: открывает файл захвата и даёт агенту те же инструменты,
 * что и сервер внутри unimon ("Агент -> Сервер MCP для агента").
 *
 *   unimon_mcp capture.umrec [--port 8765]
 *
 * Нужен там, где окно не запускают: на машине без экрана, в автоматической
 * проверке, для разбора захвата без участия человека. Метки агент пишет в файл
 * меток рядом с захватом - unimon покажет их, когда этот захват откроют.
 * Инструмент show здесь ничего не делает: показывать некому.
 */

#include "unimon/engine/engine.h"
#include "unimon/agent/query.h"
#include "unimon/agent/mcpserver.h"

#include <QCommandLineParser>
#include <QCoreApplication>

#include <cstdio>

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCommandLineParser parser;

    parser.setApplicationDescription(QStringLiteral("MCP server for a unimon capture file"));
    parser.addHelpOption();
    parser.addPositionalArgument(QStringLiteral("capture"), QStringLiteral("Capture file (.umrec)."));
    parser.addOption({QStringLiteral("port"), QStringLiteral("TCP port on 127.0.0.1."), QStringLiteral("port"),
                      QStringLiteral("8765")});
    parser.process(app);

    if (parser.positionalArguments().size() != 1) {
        std::fprintf(stderr, "usage: unimon_mcp <capture.umrec> [--port N]\n");
        return 1;
    }

    const int port = parser.value(QStringLiteral("port")).toInt();

    if (port < 0 || port > 65535) {
        std::fprintf(stderr, "bad port\n");
        return 1;
    }

    um::Engine engine;
    QString error;

    if (!engine.openCapture(parser.positionalArguments().first(), &error)) {
        std::fprintf(stderr, "cannot open capture: %s\n", qPrintable(error));
        return 1;
    }

    um::CaptureQuery query(engine.registry(), engine.marks());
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

    std::printf("serving %s on http://127.0.0.1:%d/mcp\n", qPrintable(parser.positionalArguments().first()),
                server.port());
    std::fflush(stdout);

    return QCoreApplication::exec();
}
