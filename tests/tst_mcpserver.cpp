#include "unimon/agent/mcpserver.h"

#include <QtTest>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpSocket>

using namespace um;

namespace {

constexpr TimeUs kSec = 1000000;

struct Response {
    int status = 0;
    QMap<QByteArray, QByteArray> headers; // имена в нижнем регистре
    QByteArray body;

    QJsonObject json() const { return QJsonDocument::fromJson(body).object(); }
};

/* Клиент: сырой HTTP по одному соединению. */
class Client
{
public:
    bool connectTo(const quint16 port)
    {
        m_socket.connectToHost(QHostAddress::LocalHost, port);

        return m_socket.waitForConnected(3000);
    }

    void send(const QByteArray &data)
    {
        m_socket.write(data);
        m_socket.flush();
    }

    /* Ждёт один ответ целиком (ответ 100 Continue - тоже ответ); остаток потока остаётся в буфере. */
    bool read(Response &out, const int timeoutMs = 5000)
    {
        QElapsedTimer timer;

        timer.start();

        for (;;) {
            m_buffer += m_socket.readAll();

            const int headEnd = m_buffer.indexOf("\r\n\r\n");

            if (headEnd >= 0) {
                const QList<QByteArray> lines = m_buffer.left(headEnd).split('\n');
                Response r;

                r.status = lines[0].split(' ').value(1).toInt();

                for (int i = 1; i < lines.size(); i++) {
                    const int colon = lines[i].indexOf(':');

                    r.headers.insert(lines[i].left(colon).trimmed().toLower(), lines[i].mid(colon + 1).trimmed());
                }

                const int length = r.headers.value("content-length", "0").toInt();

                if (m_buffer.size() >= headEnd + 4 + length) {
                    r.body = m_buffer.mid(headEnd + 4, length);
                    m_buffer.remove(0, headEnd + 4 + length);
                    out = r;

                    return true;
                }
            }

            if (timer.elapsed() > timeoutMs) {
                return false;
            }

            QTest::qWait(5);
        }
    }

    /* Соединение закрыто сервером (и никаких лишних данных не осталось). */
    bool closedByServer(const int timeoutMs = 3000)
    {
        QElapsedTimer timer;

        timer.start();

        while (m_socket.state() != QAbstractSocket::UnconnectedState && timer.elapsed() < timeoutMs) {
            m_buffer += m_socket.readAll();
            QTest::qWait(5);
        }

        return m_socket.state() == QAbstractSocket::UnconnectedState;
    }

    QTcpSocket &socket() { return m_socket; }

private:
    QTcpSocket m_socket;
    QByteArray m_buffer;
};

QByteArray head(const qint64 length, const QByteArray &extra = QByteArray(), const QByteArray &request = "POST /mcp HTTP/1.1")
{
    return request + "\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nAccept: application/json, text/event-stream\r\n"
           "Content-Length: " + QByteArray::number(length) + "\r\n" + extra + "\r\n";
}

QByteArray post(const QByteArray &body, const QByteArray &extra = QByteArray())
{
    return head(body.size(), extra) + body;
}

QByteArray rpc(const QJsonValue &id, const QString &method, const QJsonObject &params = QJsonObject())
{
    QJsonObject o{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("method"), method}};

    if (!id.isUndefined()) {
        o.insert(QStringLiteral("id"), id);
    }

    if (!params.isEmpty()) {
        o.insert(QStringLiteral("params"), params);
    }

    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

QByteArray call(const int id, const QString &tool, const QJsonObject &args = QJsonObject())
{
    return rpc(id, QStringLiteral("tools/call"), QJsonObject{{QStringLiteral("name"), tool}, {QStringLiteral("arguments"), args}});
}

} // namespace

class TestMcpserver : public QObject
{
    Q_OBJECT

private:
    /* Реестр с одним сигналом, метками, запросами и сервером на порту, выбранном системой. */
    struct Server {
        Registry registry;
        MarkStore marks;
        CaptureQuery query{&registry, &marks};
        McpServer server{&query};

        Server()
        {
            registry.startClock(0);
            registry.stopClock(7 * kSec);

            const int device = registry.ensureDevice(QStringLiteral("T"), QStringLiteral("test"));
            const int group = registry.ensureGroup(device, QStringLiteral("G"));
            const quint32 generation = registry.device(device).clock.feed(kSec, kSec).generation;
            const int id = registry.defineSignal(group, QStringLiteral("S"), ValueKind::Unsigned, 8, nullptr);

            registry.signal(id).series.append(kSec, kSec, 5, generation);
        }

        quint16 start()
        {
            QString error;

            if (!server.listen(0, &error)) {
                QTest::qFail(qPrintable(error), __FILE__, __LINE__);
            }

            return server.port();
        }
    };

    /* Один запрос - один ответ на свежем соединении. */
    static Response exchange(Server &s, const QByteArray &request)
    {
        Client c;
        Response r;

        if (!c.connectTo(s.server.port())) {
            QTest::qFail("connect failed", __FILE__, __LINE__);

            return r;
        }

        c.send(request);

        if (!c.read(r)) {
            QTest::qFail("no response", __FILE__, __LINE__);
        }

        return r;
    }

private slots:
    void listenAndClose()
    {
        Server s;

        QVERIFY(!s.server.isListening());
        QCOMPARE(s.server.port(), quint16(0));

        const quint16 port = s.start();

        QVERIFY(s.server.isListening());
        QVERIFY(port != 0);

        Client c;

        QVERIFY(c.connectTo(port));
        QTest::qWait(50);

        s.server.close();
        QVERIFY(!s.server.isListening());
        QCOMPARE(s.server.port(), quint16(0));
        QVERIFY(c.closedByServer());

        Client again;

        QVERIFY(!again.connectTo(port));

        /* Можно запустить заново. */
        QVERIFY(s.server.listen(0));
        QVERIFY(s.server.isListening());
    }

    void initializeNegotiatesVersion()
    {
        Server s;
        QSignalSpy spy(&s.server, &McpServer::requestHandled);

        s.start();

        const auto init = [&s](const QString &version) {
            return exchange(s, post(rpc(1, QStringLiteral("initialize"),
                                        QJsonObject{{QStringLiteral("protocolVersion"), version},
                                                    {QStringLiteral("capabilities"), QJsonObject()},
                                                    {QStringLiteral("clientInfo"), QJsonObject{{QStringLiteral("name"), QStringLiteral("t")},
                                                                                                {QStringLiteral("version"), QStringLiteral("1")}}}})));
        };

        Response r = init(QStringLiteral("2025-06-18"));
        QJsonObject result = r.json().value(QStringLiteral("result")).toObject();

        QCOMPARE(r.status, 200);
        QCOMPARE(r.headers.value("content-type"), QByteArray("application/json"));
        QVERIFY(!r.headers.contains("mcp-session-id"));
        QCOMPARE(r.json().value(QStringLiteral("jsonrpc")).toString(), QStringLiteral("2.0"));
        QCOMPARE(r.json().value(QStringLiteral("id")).toInt(), 1);
        QCOMPARE(result.value(QStringLiteral("protocolVersion")).toString(), QStringLiteral("2025-06-18"));
        QVERIFY(result.value(QStringLiteral("capabilities")).toObject().contains(QStringLiteral("tools")));
        QCOMPARE(result.value(QStringLiteral("serverInfo")).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("unimon"));
        QVERIFY(!result.value(QStringLiteral("serverInfo")).toObject().value(QStringLiteral("version")).toString().isEmpty());

        /* Версия, которой нет, - наша новейшая. */
        r = init(QStringLiteral("1999-01-01"));
        QCOMPARE(r.json().value(QStringLiteral("result")).toObject().value(QStringLiteral("protocolVersion")).toString(), QStringLiteral("2025-11-25"));
        r = init(QStringLiteral("2026-07-28"));
        QCOMPARE(r.json().value(QStringLiteral("result")).toObject().value(QStringLiteral("protocolVersion")).toString(), QStringLiteral("2025-11-25"));
        r = init(QStringLiteral("2024-11-05"));
        QCOMPARE(r.json().value(QStringLiteral("result")).toObject().value(QStringLiteral("protocolVersion")).toString(), QStringLiteral("2024-11-05"));

        /* Служебный запрос: инструмента нет. */
        QCOMPARE(spy.size(), 4);
        QCOMPARE(spy[0][0].toString(), QString());

        /* Без версии - ошибка параметров, но не ошибка HTTP; id-строка возвращается как есть. */
        r = exchange(s, post(rpc(QStringLiteral("abc"), QStringLiteral("initialize"), QJsonObject{{QStringLiteral("x"), 1}})));
        QCOMPARE(r.status, 200);
        QCOMPARE(r.json().value(QStringLiteral("id")).toString(), QStringLiteral("abc"));
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32602);
    }

    void notificationsGet202()
    {
        Server s;

        s.start();

        Response r = exchange(s, post(rpc(QJsonValue(QJsonValue::Undefined), QStringLiteral("notifications/initialized"))));

        QCOMPARE(r.status, 202);
        QVERIFY(r.body.isEmpty());

        r = exchange(s, post(rpc(QJsonValue(QJsonValue::Undefined), QStringLiteral("notifications/anything"), QJsonObject{{QStringLiteral("a"), 1}})));
        QCOMPARE(r.status, 202);
        QVERIFY(r.body.isEmpty());

        /* Ответ клиента (запросов от сервера нет) принимается молча. */
        r = exchange(s, post(R"({"jsonrpc":"2.0","id":3,"result":{}})"));
        QCOMPARE(r.status, 202);
        QVERIFY(r.body.isEmpty());
    }

    void pingAndToolsList()
    {
        Server s;

        s.start();

        Response r = exchange(s, post(rpc(7, QStringLiteral("ping"))));

        QCOMPARE(r.status, 200);
        QCOMPARE(r.json().value(QStringLiteral("id")).toInt(), 7);
        QVERIFY(r.json().value(QStringLiteral("result")).isObject());
        QVERIFY(r.json().value(QStringLiteral("result")).toObject().isEmpty());

        r = exchange(s, post(rpc(8, QStringLiteral("tools/list"))));

        const QJsonArray tools = r.json().value(QStringLiteral("result")).toObject().value(QStringLiteral("tools")).toArray();

        QCOMPARE(r.status, 200);
        QCOMPARE(tools.size(), CaptureQuery::tools().size());
        QCOMPARE(tools[0].toObject().value(QStringLiteral("name")).toString(), QStringLiteral("capture_info"));
        QVERIFY(tools[0].toObject().value(QStringLiteral("inputSchema")).isObject());
        QCOMPARE(tools, CaptureQuery::tools());
    }

    void toolCallSucceeds()
    {
        Server s;
        QSignalSpy spy(&s.server, &McpServer::requestHandled);

        s.start();

        const Response r = exchange(s, post(call(9, QStringLiteral("capture_info"))));
        const QJsonObject result = r.json().value(QStringLiteral("result")).toObject();
        const QJsonArray content = result.value(QStringLiteral("content")).toArray();

        QCOMPARE(r.status, 200);
        QCOMPARE(r.json().value(QStringLiteral("id")).toInt(), 9);
        QCOMPARE(result.value(QStringLiteral("isError")).toBool(true), false);
        QCOMPARE(content.size(), 1);
        QCOMPARE(content[0].toObject().value(QStringLiteral("type")).toString(), QStringLiteral("text"));

        const QByteArray text = content[0].toObject().value(QStringLiteral("text")).toString().toUtf8();
        const QJsonObject info = QJsonDocument::fromJson(text).object();

        QCOMPARE(info.value(QStringLiteral("duration_us")).toVariant().toLongLong(), qint64(7 * kSec));
        QVERIFY(!text.contains('\n'));
        QVERIFY(!text.contains(": "));

        QCOMPARE(spy.size(), 1);
        QCOMPARE(spy[0][0].toString(), QStringLiteral("capture_info"));

        /* Аргументы доходят до инструмента. */
        const Response v = exchange(s, post(call(10, QStringLiteral("value_at"),
                                                 QJsonObject{{QStringLiteral("signals"), QJsonArray{QStringLiteral("T/G/S")}}, {QStringLiteral("time_us"), kSec}})));
        const QJsonObject value = QJsonDocument::fromJson(v.json().value(QStringLiteral("result")).toObject().value(QStringLiteral("content")).toArray()[0].toObject()
                                                              .value(QStringLiteral("text")).toString().toUtf8())
                                      .object();

        QCOMPARE(value.value(QStringLiteral("values")).toArray()[0].toObject().value(QStringLiteral("value")).toInt(), 5);
        QCOMPARE(spy.size(), 2);
        QCOMPARE(spy[1][0].toString(), QStringLiteral("value_at"));
    }

    void toolErrorIsNotRpcError()
    {
        Server s;

        s.start();

        Response r = exchange(s, post(call(1, QStringLiteral("changes"), QJsonObject{{QStringLiteral("signal"), QStringLiteral("T/G/NOPE")}})));
        QJsonObject result = r.json().value(QStringLiteral("result")).toObject();

        QCOMPARE(r.status, 200);
        QVERIFY(!r.json().contains(QStringLiteral("error")));
        QVERIFY(result.value(QStringLiteral("isError")).toBool());
        QVERIFY(result.value(QStringLiteral("content")).toArray()[0].toObject().value(QStringLiteral("text")).toString().contains(QStringLiteral("Unknown signal")));

        /* Неизвестный инструмент - тоже ошибка инструмента. */
        r = exchange(s, post(call(2, QStringLiteral("nope"))));
        result = r.json().value(QStringLiteral("result")).toObject();
        QVERIFY(result.value(QStringLiteral("isError")).toBool());
        QVERIFY(result.value(QStringLiteral("content")).toArray()[0].toObject().value(QStringLiteral("text")).toString().contains(QStringLiteral("Unknown tool")));

        /* Блокировка окна приходит так же. */
        s.query.setBlocked(QStringLiteral("capture in progress"));
        r = exchange(s, post(call(3, QStringLiteral("capture_info"))));
        result = r.json().value(QStringLiteral("result")).toObject();
        QVERIFY(result.value(QStringLiteral("isError")).toBool());
        QCOMPARE(result.value(QStringLiteral("content")).toArray()[0].toObject().value(QStringLiteral("text")).toString(), QStringLiteral("capture in progress"));

        /* Нет имени инструмента или аргументы не объект - это уже ошибка параметров JSON-RPC. */
        r = exchange(s, post(rpc(4, QStringLiteral("tools/call"), QJsonObject{{QStringLiteral("arguments"), QJsonObject()}})));
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32602);
        r = exchange(s, post(rpc(5, QStringLiteral("tools/call"), QJsonObject{{QStringLiteral("name"), QStringLiteral("capture_info")}, {QStringLiteral("arguments"), QJsonArray()}})));
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32602);
    }

    void unknownMethod()
    {
        Server s;

        s.start();

        const Response r = exchange(s, post(rpc(11, QStringLiteral("resources/list"))));

        QCOMPARE(r.status, 200);
        QCOMPARE(r.json().value(QStringLiteral("id")).toInt(), 11);
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32601);
        QVERIFY(!r.json().contains(QStringLiteral("result")));
    }

    void brokenJsonAndBadRequests()
    {
        Server s;

        s.start();

        Response r = exchange(s, post("{not json"));

        QCOMPARE(r.status, 400);
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32700);
        QVERIFY(r.json().value(QStringLiteral("id")).isNull());

        r = exchange(s, post(""));
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32700);

        /* Верный JSON, но не запрос JSON-RPC. */
        r = exchange(s, post(R"({"hello":1})"));
        QCOMPARE(r.status, 400);
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32600);

        r = exchange(s, post(R"({"jsonrpc":"1.0","id":1,"method":"ping"})"));
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32600);

        r = exchange(s, post(R"({"jsonrpc":"2.0","id":null,"method":"ping"})"));
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32600);

        r = exchange(s, post("[]"));
        QCOMPARE(r.status, 400);
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32600);

        /* Параметры не объект. */
        r = exchange(s, post(R"({"jsonrpc":"2.0","id":1,"method":"tools/list","params":[1]})"));
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32602);

        /* Сервер жив после всего этого. */
        QCOMPARE(exchange(s, post(rpc(1, QStringLiteral("ping")))).status, 200);
    }

    void batchIsHandled()
    {
        Server s;

        s.start();

        const QByteArray body = "[" + rpc(1, QStringLiteral("ping")) + "," + rpc(QJsonValue(QJsonValue::Undefined), QStringLiteral("notifications/initialized")) + ","
                                + rpc(2, QStringLiteral("nope")) + "]";
        const Response r = exchange(s, post(body));
        const QJsonArray replies = QJsonDocument::fromJson(r.body).array();

        QCOMPARE(r.status, 200);
        QCOMPARE(replies.size(), 2);
        QCOMPARE(replies[0].toObject().value(QStringLiteral("id")).toInt(), 1);
        QCOMPARE(replies[1].toObject().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32601);

        /* Одни уведомления - 202. */
        QCOMPARE(exchange(s, post("[" + rpc(QJsonValue(QJsonValue::Undefined), QStringLiteral("notifications/initialized")) + "]")).status, 202);
    }

    void getAndOtherMethods()
    {
        Server s;

        s.start();

        Response r = exchange(s, head(0, "Accept: text/event-stream\r\n", "GET /mcp HTTP/1.1"));

        QCOMPARE(r.status, 405);
        QCOMPARE(r.headers.value("allow"), QByteArray("POST"));
        QVERIFY(!r.headers.contains("mcp-session-id"));

        r = exchange(s, head(0, QByteArray(), "DELETE /mcp HTTP/1.1"));
        QCOMPARE(r.status, 405);

        r = exchange(s, head(2, QByteArray(), "POST /other HTTP/1.1") + "{}");
        QCOMPARE(r.status, 404);

        /* Строка запроса с параметрами - тот же адрес. */
        r = exchange(s, head(0, QByteArray(), "GET /mcp?x=1 HTTP/1.1"));
        QCOMPARE(r.status, 405);

        r = exchange(s, head(0, QByteArray(), "BROKEN\r\n"));
        QCOMPARE(r.status, 400);
    }

    void foreignOriginIsForbidden()
    {
        Server s;

        s.start();

        const QByteArray ping = rpc(1, QStringLiteral("ping"));

        QCOMPARE(exchange(s, post(ping, "Origin: https://evil.example\r\n")).status, 403);
        QCOMPARE(exchange(s, post(ping, "Origin: http://localhost.evil.example\r\n")).status, 403);
        QCOMPARE(exchange(s, post(ping, "Origin: null\r\n")).status, 403);
        QCOMPARE(exchange(s, post(ping, "Origin: http://127.0.0.1.evil.example:80\r\n")).status, 403);

        /* GET тоже проверяется раньше всего прочего. */
        QCOMPARE(exchange(s, head(0, "Origin: https://evil.example\r\n", "GET /mcp HTTP/1.1")).status, 403);

        /* Локальные страницы допускаются, без Origin (клиенты командной строки) - тоже. */
        QCOMPARE(exchange(s, post(ping, "Origin: http://localhost:3000\r\n")).status, 200);
        QCOMPARE(exchange(s, post(ping, "Origin: http://127.0.0.1\r\n")).status, 200);
        QCOMPARE(exchange(s, post(ping, "Origin: http://[::1]:8080\r\n")).status, 200);
        QCOMPARE(exchange(s, post(ping)).status, 200);
    }

    void protocolVersionHeader()
    {
        Server s;

        s.start();

        const QByteArray ping = rpc(1, QStringLiteral("ping"));

        QCOMPARE(exchange(s, post(ping, "MCP-Protocol-Version: 2025-06-18\r\n")).status, 200);
        QCOMPARE(exchange(s, post(ping, "mcp-protocol-version: 2025-11-25\r\n")).status, 200);
        QCOMPARE(exchange(s, post(ping, "MCP-Protocol-Version: 2025-03-26\r\n")).status, 200);

        /* Неизвестная (в том числе новее нашей) версия - 400, клиент откатывается на старую. */
        const Response r = exchange(s, post(ping, "MCP-Protocol-Version: 2026-07-28\r\n"));

        QCOMPARE(r.status, 400);
        QVERIFY(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString().contains(QStringLiteral("2025-11-25")));
        QCOMPARE(exchange(s, post(ping, "MCP-Protocol-Version: bogus\r\n")).status, 400);

        /* Идентификатор сессии, если клиент его шлёт, игнорируется. */
        QCOMPARE(exchange(s, post(ping, "Mcp-Session-Id: abc\r\n")).status, 200);
    }

    void bodyInTwoChunks()
    {
        Server s;

        s.start();

        Client c;
        Response r;
        const QByteArray body = call(1, QStringLiteral("capture_info"));
        const QByteArray whole = post(body);
        const int headLength = whole.size() - body.size();

        QVERIFY(c.connectTo(s.server.port()));

        /* Голова и половина тела, потом остальное. */
        c.send(whole.left(headLength + body.size() / 2));
        QTest::qWait(60);
        QVERIFY(!c.read(r, 50));
        c.send(whole.mid(headLength + body.size() / 2));
        QVERIFY(c.read(r));
        QCOMPARE(r.status, 200);
        QVERIFY(!r.json().value(QStringLiteral("result")).toObject().value(QStringLiteral("isError")).toBool());

        /* Голова разорвана посреди заголовка и по байтам тела. */
        c.send(whole.left(20));
        QTest::qWait(30);
        c.send(whole.mid(20, headLength - 20 + 3));
        QTest::qWait(30);

        for (int i = headLength + 3; i < whole.size(); i++) {
            c.send(whole.mid(i, 1));
        }

        QVERIFY(c.read(r));
        QCOMPARE(r.status, 200);
        QCOMPARE(r.json().value(QStringLiteral("id")).toInt(), 1);
    }

    void severalRequestsOnOneConnection()
    {
        Server s;
        QSignalSpy spy(&s.server, &McpServer::requestHandled);

        s.start();

        Client c;
        Response r;

        QVERIFY(c.connectTo(s.server.port()));

        c.send(post(rpc(1, QStringLiteral("ping"))));
        QVERIFY(c.read(r));
        QCOMPARE(r.status, 200);
        QCOMPARE(r.headers.value("connection").toLower(), QByteArray("keep-alive"));
        QCOMPARE(r.json().value(QStringLiteral("id")).toInt(), 1);

        c.send(post(call(2, QStringLiteral("capture_info"))));
        QVERIFY(c.read(r));
        QCOMPARE(r.json().value(QStringLiteral("id")).toInt(), 2);

        /* Два запроса одним куском (конвейер) - два ответа по порядку. */
        c.send(post(rpc(3, QStringLiteral("ping"))) + post(rpc(4, QStringLiteral("tools/list"))));
        QVERIFY(c.read(r));
        QCOMPARE(r.json().value(QStringLiteral("id")).toInt(), 3);
        QVERIFY(c.read(r));
        QCOMPARE(r.json().value(QStringLiteral("id")).toInt(), 4);

        /* Ошибка запроса не рвёт соединение, 404 и 405 - тоже. */
        c.send(head(0, QByteArray(), "GET /mcp HTTP/1.1"));
        QVERIFY(c.read(r));
        QCOMPARE(r.status, 405);
        c.send(post(rpc(5, QStringLiteral("ping"))));
        QVERIFY(c.read(r));
        QCOMPARE(r.status, 200);
        QCOMPARE(spy.size(), 5);
        QCOMPARE(c.socket().state(), QAbstractSocket::ConnectedState);
    }

    void connectionCloseAndHttp10()
    {
        Server s;

        s.start();

        Client c;
        Response r;

        QVERIFY(c.connectTo(s.server.port()));
        c.send(post(rpc(1, QStringLiteral("ping")), "Connection: close\r\n"));
        QVERIFY(c.read(r));
        QCOMPARE(r.status, 200);
        QCOMPARE(r.headers.value("connection").toLower(), QByteArray("close"));
        QVERIFY(c.closedByServer());

        Client old;

        QVERIFY(old.connectTo(s.server.port()));
        old.send(head(rpc(1, QStringLiteral("ping")).size(), QByteArray(), "POST /mcp HTTP/1.0") + rpc(1, QStringLiteral("ping")));
        QVERIFY(old.read(r));
        QCOMPARE(r.status, 200);
        QVERIFY(old.closedByServer());
    }

    void expectContinue()
    {
        Server s;

        s.start();

        Client c;
        Response r;
        const QByteArray body = rpc(1, QStringLiteral("ping"));

        QVERIFY(c.connectTo(s.server.port()));
        c.send(head(body.size(), "Expect: 100-continue\r\n"));
        QVERIFY(c.read(r));
        QCOMPARE(r.status, 100);
        c.send(body);
        QVERIFY(c.read(r));
        QCOMPARE(r.status, 200);
    }

    void tooLargeBodyIs413()
    {
        Server s;

        s.start();

        /* Тело целиком больше предела: ответ получен, хотя клиент ещё отправляет. */
        Client c;
        Response r;
        const QByteArray big(McpServer::kMaxBody + 4096, 'x');

        QVERIFY(c.connectTo(s.server.port()));
        c.send(head(big.size()) + big);
        QVERIFY(c.read(r));
        QCOMPARE(r.status, 413);
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32600);
        QCOMPARE(r.headers.value("connection").toLower(), QByteArray("close"));

        /* Только голова с огромным Content-Length: ответ приходит сразу, тела никто не ждёт. */
        Client h;

        QVERIFY(h.connectTo(s.server.port()));
        h.send(head(Q_INT64_C(5000000000)));
        QVERIFY(h.read(r));
        QCOMPARE(r.status, 413);

        /* Тело ровно в предел принимается (ответ - ошибка разбора JSON, а не 413). */
        Client e;

        QVERIFY(e.connectTo(s.server.port()));
        e.send(head(McpServer::kMaxBody) + QByteArray(McpServer::kMaxBody, ' '));
        QVERIFY(e.read(r));
        QCOMPARE(r.status, 400);
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32700);

        /* Сервер после этого работает. */
        QCOMPARE(exchange(s, post(rpc(1, QStringLiteral("ping")))).status, 200);
    }

    void malformedHeaders()
    {
        Server s;

        s.start();

        QCOMPARE(exchange(s, head(0, "Content-Length: abc\r\n").replace("Content-Length: 0\r\n", QByteArray())).status, 400);
        QCOMPARE(exchange(s, "POST /mcp HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n").status, 501);

        /* Слишком длинная голова. */
        Client c;
        Response r;

        QVERIFY(c.connectTo(s.server.port()));
        c.send("POST /mcp HTTP/1.1\r\nX-Long: " + QByteArray(40000, 'a') + "\r\n\r\n");
        QVERIFY(c.read(r));
        QCOMPARE(r.status, 431);
    }

    void closeDropsClients()
    {
        Server s;

        s.start();

        Client c;

        QVERIFY(c.connectTo(s.server.port()));
        QCOMPARE(exchange(s, post(rpc(1, QStringLiteral("ping")))).status, 200);

        s.server.close();
        QVERIFY(c.closedByServer());
    }
};

QTEST_GUILESS_MAIN(TestMcpserver)
#include "tst_mcpserver.moc"
