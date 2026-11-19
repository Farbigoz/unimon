#include "unimon/agent/mcpserver.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStringList>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>

namespace um {

namespace {

/* Версии протокола с рукопожатием initialize, от новой к старой. */
const QStringList &supportedVersions()
{
    static const QStringList versions = {QStringLiteral("2025-11-25"), QStringLiteral("2025-06-18"),
                                         QStringLiteral("2025-03-26"), QStringLiteral("2024-11-05")};

    return versions;
}

constexpr int kMaxHead = 16 * 1024; // голова запроса (строка запроса и заголовки)
constexpr int kDrainMs = 2000;      // сколько после ответа "слишком большое тело" ещё принимается и выбрасывается

constexpr int kParseError = -32700;
constexpr int kInvalidRequest = -32600;
constexpr int kMethodNotFound = -32601;
constexpr int kInvalidParams = -32602;

const char kInstructions[] =
    "Read-only analysis of a diagnostics capture (value changes of signals on a common time axis). "
    "All times are integer microseconds from the start of the capture. Start with capture_info, then list_signals "
    "(use filter), then value_at / changes / find / durations / stats. Use add_mark to point the user to a place "
    "and show to scroll their window there. Answers are size-limited: use limit/offset and narrow the interval.";

QByteArray statusLine(const int status)
{
    switch (status) {
    case 200:
        return "200 OK";
    case 202:
        return "202 Accepted";
    case 400:
        return "400 Bad Request";
    case 403:
        return "403 Forbidden";
    case 404:
        return "404 Not Found";
    case 405:
        return "405 Method Not Allowed";
    case 413:
        return "413 Payload Too Large";
    case 431:
        return "431 Request Header Fields Too Large";
    case 501:
        return "501 Not Implemented";
    default:
        break;
    }

    return QByteArray::number(status) + " Error";
}

QJsonObject rpcError(const QJsonValue &id, const int code, const QString &message)
{
    return QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                       {QStringLiteral("id"), id},
                       {QStringLiteral("error"),
                        QJsonObject{{QStringLiteral("code"), code}, {QStringLiteral("message"), message}}}};
}

QJsonObject rpcResult(const QJsonValue &id, const QJsonObject &result)
{
    return QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), id}, {QStringLiteral("result"), result}};
}

bool isLocalHost(const QString &host)
{
    return host == QLatin1String("localhost") || host == QLatin1String("127.0.0.1") || host == QLatin1String("::1")
           || host == QLatin1String("[::1]");
}

/* Origin допустим, если это страница с localhost; "null" и чужие сайты - нет. */
bool originAllowed(const QByteArray &origin)
{
    const QUrl url(QString::fromLatin1(origin));

    return url.isValid() && !url.scheme().isEmpty() && isLocalHost(url.host().toLower());
}

QByteArray compact(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

} // namespace

McpServer::McpServer(CaptureQuery *query, QObject *parent)
    : QObject(parent), m_query(query)
{
    connect(&m_server, &QTcpServer::newConnection, this, &McpServer::onNewConnection);
}

McpServer::~McpServer()
{
    close();
}

bool McpServer::listen(const quint16 port, QString *error)
{
    close();

    if (!m_server.listen(QHostAddress::LocalHost, port)) {
        if (error) {
            *error = m_server.errorString();
        }

        return false;
    }

    return true;
}

void McpServer::close()
{
    m_server.close();

    const QList<QTcpSocket *> sockets = m_connections.keys();

    m_connections.clear();

    for (QTcpSocket *socket : sockets) {
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
    }
}

void McpServer::onNewConnection()
{
    while (m_server.hasPendingConnections()) {
        QTcpSocket *socket = m_server.nextPendingConnection();

        m_connections.insert(socket, Connection());
        connect(socket, &QTcpSocket::readyRead, this, [this, socket]() { onReadyRead(socket); });
        connect(socket, &QTcpSocket::disconnected, this, [this, socket]() {
            m_connections.remove(socket);
            socket->deleteLater();
        });
    }
}

void McpServer::onReadyRead(QTcpSocket *socket)
{
    const auto it = m_connections.find(socket);

    if (it == m_connections.end()) {
        return;
    }

    const QByteArray data = socket->readAll();

    if (it->discarding) {
        return;
    }

    it->buffer.append(data);
    processBuffer(socket);
}

void McpServer::processBuffer(QTcpSocket *socket)
{
    for (;;) {
        const auto it = m_connections.find(socket);

        if (it == m_connections.end() || it->discarding) {
            return;
        }

        const int headEnd = it->buffer.indexOf("\r\n\r\n");

        if (headEnd < 0 || headEnd > kMaxHead) {
            if (it->buffer.size() > kMaxHead) {
                respondError(socket, 431, kInvalidRequest, QStringLiteral("Request headers are too large."), false);
                socket->disconnectFromHost();
            }

            return;
        }

        const QList<QByteArray> lines = it->buffer.left(headEnd).split('\n');
        const QList<QByteArray> request = lines.value(0).trimmed().split(' ');

        if (request.size() != 3 || !request[2].startsWith("HTTP/1.")) {
            respondError(socket, 400, kInvalidRequest, QStringLiteral("Malformed HTTP request line."), false);
            socket->disconnectFromHost();

            return;
        }

        QHash<QByteArray, QByteArray> headers;

        for (int i = 1; i < lines.size(); i++) {
            const int colon = lines[i].indexOf(':');

            if (colon > 0) {
                headers.insert(lines[i].left(colon).trimmed().toLower(), lines[i].mid(colon + 1).trimmed());
            }
        }

        const bool http10 = (request[2] == "HTTP/1.0");
        const QByteArray connection = headers.value("connection").toLower();
        const bool keepAlive = http10 ? connection.contains("keep-alive") : !connection.contains("close");

        if (headers.contains("transfer-encoding")) {
            respondError(socket, 501, kInvalidRequest, QStringLiteral("Transfer-Encoding is not supported; send Content-Length."), false);
            socket->disconnectFromHost();

            return;
        }

        bool ok = true;
        const qint64 length = headers.contains("content-length") ? headers.value("content-length").toLongLong(&ok) : 0;

        if (!ok || length < 0) {
            respondError(socket, 400, kInvalidRequest, QStringLiteral("Bad Content-Length."), false);
            socket->disconnectFromHost();

            return;
        }

        if (length > kMaxBody) {
            respondError(socket, 413, kInvalidRequest, QStringLiteral("Request body is too large (limit %1 bytes).").arg(kMaxBody), false);

            /* Тело ещё идёт: закрыв соединение сразу, клиент потерял бы ответ (сброс соединения) - дочитываем и выбрасываем. */
            it->discarding = true;
            it->buffer.clear();
            QTimer::singleShot(kDrainMs, socket, [socket]() { socket->disconnectFromHost(); });

            return;
        }

        const int total = headEnd + 4 + static_cast<int>(length);

        if (it->buffer.size() < total) {
            if (!it->continueSent && headers.value("expect").toLower() == "100-continue") {
                it->continueSent = true;
                socket->write("HTTP/1.1 100 Continue\r\n\r\n");
            }

            return;
        }

        const QByteArray body = it->buffer.mid(headEnd + 4, static_cast<int>(length));
        const QString target = QString::fromLatin1(request[1]);
        const int query = target.indexOf(QLatin1Char('?'));
        const QString path = (query < 0) ? target : target.left(query);

        it->buffer.remove(0, total);
        it->continueSent = false;

        if (!handleRequest(socket, request[0], path, headers, body, keepAlive)) {
            socket->disconnectFromHost();

            return;
        }
    }
}

bool McpServer::handleRequest(QTcpSocket *socket, const QByteArray &method, const QString &path,
                              const QHash<QByteArray, QByteArray> &headers, const QByteArray &body, const bool keepAlive)
{
    if (headers.contains("origin") && !originAllowed(headers.value("origin"))) {
        respondError(socket, 403, kInvalidRequest, QStringLiteral("Forbidden origin."), keepAlive);

        return keepAlive;
    }

    if (path != QLatin1String("/mcp")) {
        respondError(socket, 404, kInvalidRequest, QStringLiteral("Not found; the MCP endpoint is /mcp."), keepAlive);

        return keepAlive;
    }

    if (method != "POST") {
        /* Потока сообщений от сервера (GET) и сессий (DELETE) нет. */
        respondError(socket, 405, kInvalidRequest, QStringLiteral("Method not allowed; use POST."), keepAlive, "Allow: POST\r\n");

        return keepAlive;
    }

    if (headers.contains("mcp-protocol-version")
        && !supportedVersions().contains(QString::fromLatin1(headers.value("mcp-protocol-version")))) {
        respondError(socket, 400, kInvalidRequest,
                     QStringLiteral("Unsupported MCP-Protocol-Version. Supported: %1.").arg(supportedVersions().join(QStringLiteral(", "))),
                     keepAlive);

        return keepAlive;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);

    if (parseError.error != QJsonParseError::NoError || (!doc.isObject() && !doc.isArray())) {
        respondError(socket, 400, kParseError, QStringLiteral("Parse error: invalid JSON."), keepAlive);

        return keepAlive;
    }

    /* Пачка сообщений (так было в 2025-03-26) обрабатывается по очереди. */
    const bool batch = doc.isArray();
    QJsonArray messages = doc.array();
    QJsonArray replies;
    bool allValid = true;

    if (!batch) {
        messages.append(doc.object());
    }

    if (messages.isEmpty()) {
        respondError(socket, 400, kInvalidRequest, QStringLiteral("Invalid request: empty batch."), keepAlive);

        return keepAlive;
    }

    for (const QJsonValue message : messages) {
        QString tool;
        bool valid = true;
        const QJsonObject reply = handleMessage(message, &tool, &valid);

        allValid = allValid && valid;

        if (!reply.isEmpty()) {
            replies.append(reply);
        }

        emit requestHandled(tool);
    }

    if (replies.isEmpty()) {
        respond(socket, 202, QByteArray(), keepAlive);
    } else if (batch) {
        respond(socket, 200, QJsonDocument(replies).toJson(QJsonDocument::Compact), keepAlive);
    } else {
        /* Непригодное сообщение - ошибка запроса; остальное, в том числе ошибки инструментов и методов, - 200. */
        respond(socket, allValid ? 200 : 400, compact(replies.first().toObject()), keepAlive);
    }

    return keepAlive;
}

QJsonObject McpServer::handleMessage(const QJsonValue &message, QString *tool, bool *valid)
{
    const QJsonObject object = message.toObject();
    const QJsonValue id = object.value(QStringLiteral("id"));
    const bool hasId = object.contains(QStringLiteral("id"));
    const bool idOk = id.isString() || id.isDouble();

    if (!message.isObject() || object.value(QStringLiteral("jsonrpc")).toString() != QLatin1String("2.0")) {
        *valid = false;

        return rpcError(QJsonValue(QJsonValue::Null), kInvalidRequest, QStringLiteral("Invalid request: not a JSON-RPC 2.0 message."));
    }

    const QJsonValue methodValue = object.value(QStringLiteral("method"));

    /* Ответ клиента на запрос сервера: запросов у нас нет, принимаем молча. */
    if (!methodValue.isString()) {
        if (hasId && (object.contains(QStringLiteral("result")) || object.contains(QStringLiteral("error")))) {
            return QJsonObject();
        }

        *valid = false;

        return rpcError(idOk ? id : QJsonValue(QJsonValue::Null), kInvalidRequest, QStringLiteral("Invalid request: 'method' is missing."));
    }

    /* Уведомление (без id): ответа нет. */
    if (!hasId) {
        return QJsonObject();
    }

    if (!idOk) {
        *valid = false;

        return rpcError(QJsonValue(QJsonValue::Null), kInvalidRequest,
                        QStringLiteral("Invalid request: 'id' must be a string or a number."));
    }

    const QString method = methodValue.toString();
    const QJsonValue paramsValue = object.value(QStringLiteral("params"));

    if (!paramsValue.isUndefined() && !paramsValue.isNull() && !paramsValue.isObject()) {
        return rpcError(id, kInvalidParams, QStringLiteral("Invalid params: must be an object."));
    }

    const QJsonObject params = paramsValue.toObject();

    if (method == QLatin1String("initialize")) {
        return handleInitialize(params, id);
    }

    if (method == QLatin1String("ping")) {
        return rpcResult(id, QJsonObject());
    }

    if (method == QLatin1String("tools/list")) {
        return rpcResult(id, QJsonObject{{QStringLiteral("tools"), CaptureQuery::tools()}});
    }

    if (method == QLatin1String("tools/call")) {
        return handleToolCall(params, id, tool);
    }

    return rpcError(id, kMethodNotFound, QStringLiteral("Method not found: %1").arg(method));
}

QJsonObject McpServer::handleInitialize(const QJsonObject &params, const QJsonValue &id)
{
    const QJsonValue requested = params.value(QStringLiteral("protocolVersion"));

    if (!requested.isString()) {
        return rpcError(id, kInvalidParams, QStringLiteral("Invalid params: 'protocolVersion' is required."));
    }

    /* Версия клиента среди поддерживаемых - её же и отвечаем, иначе - свою новейшую; клиент решает, уживаться ли. */
    const QString version = supportedVersions().contains(requested.toString()) ? requested.toString() : supportedVersions().first();
    const QString appVersion = QCoreApplication::applicationVersion().isEmpty() ? QStringLiteral("0.1")
                                                                                 : QCoreApplication::applicationVersion();

    return rpcResult(id, QJsonObject{{QStringLiteral("protocolVersion"), version},
                                     {QStringLiteral("capabilities"), QJsonObject{{QStringLiteral("tools"), QJsonObject()}}},
                                     {QStringLiteral("serverInfo"), QJsonObject{{QStringLiteral("name"), QStringLiteral("unimon")},
                                                                                {QStringLiteral("version"), appVersion}}},
                                     {QStringLiteral("instructions"), QString::fromLatin1(kInstructions)}});
}

QJsonObject McpServer::handleToolCall(const QJsonObject &params, const QJsonValue &id, QString *tool)
{
    const QJsonValue name = params.value(QStringLiteral("name"));
    const QJsonValue arguments = params.value(QStringLiteral("arguments"));

    if (!name.isString()) {
        return rpcError(id, kInvalidParams, QStringLiteral("Invalid params: 'name' is required."));
    }

    if (!arguments.isUndefined() && !arguments.isNull() && !arguments.isObject()) {
        return rpcError(id, kInvalidParams, QStringLiteral("Invalid params: 'arguments' must be an object."));
    }

    *tool = name.toString();

    QString error;
    const QJsonObject result = m_query->call(*tool, arguments.toObject(), &error);
    const bool failed = !error.isEmpty();
    const QString text = failed ? error : QString::fromUtf8(compact(result));
    const QJsonObject content{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), text}};

    return rpcResult(id, QJsonObject{{QStringLiteral("content"), QJsonArray{content}}, {QStringLiteral("isError"), failed}});
}

void McpServer::respond(QTcpSocket *socket, const int status, const QByteArray &body, const bool keepAlive,
                        const QByteArray &extraHeaders)
{
    QByteArray out = "HTTP/1.1 " + statusLine(status) + "\r\n";

    if (!body.isEmpty()) {
        out += "Content-Type: application/json\r\n";
    }

    out += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    out += "Cache-Control: no-store\r\n";
    out += keepAlive ? "Connection: keep-alive\r\n" : "Connection: close\r\n";
    out += extraHeaders;
    out += "\r\n";
    out += body;

    socket->write(out);
}

void McpServer::respondError(QTcpSocket *socket, const int status, const int code, const QString &message, const bool keepAlive,
                             const QByteArray &extraHeaders)
{
    respond(socket, status, compact(rpcError(QJsonValue(QJsonValue::Null), code, message)), keepAlive, extraHeaders);
}

} // namespace um
