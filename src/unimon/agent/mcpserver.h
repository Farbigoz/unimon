#pragma once

/*
 * MCP-сервер: даёт ИИ-агенту доступ к захвату (инструменты CaptureQuery).
 *
 * Протокол - Model Context Protocol, транспорт Streamable HTTP, один адрес
 * POST /mcp; на каждый запрос ответ - обычный JSON (Content-Type:
 * application/json), потоков SSE нет, GET отвечает 405. Сессий нет:
 * Mcp-Session-Id не выдаётся, а пришедший игнорируется. Слушает только
 * localhost, заголовок Origin чужого сайта отвергается (защита от обращения со
 * страниц браузера).
 *
 * Версии протокола: 2025-11-25, 2025-06-18, 2025-03-26, 2024-11-05 (с
 * рукопожатием initialize). Версию 2026-07-28 и новее (без initialize, с
 * заголовками Mcp-Method) сервер не знает: клиент получает 400 и откатывается
 * на initialize.
 *
 * HTTP/1.1 разбирается вручную: keep-alive, несколько запросов по одному
 * соединению, тело по частям, тело больше kMaxBody - 413. Работает в потоке
 * объекта, как и CaptureQuery.
 */

#include "unimon/agent/query.h"

#include <QHash>
#include <QHostAddress>
#include <QObject>
#include <QTcpServer>

class QTcpSocket;

namespace um {

class McpServer : public QObject
{
    Q_OBJECT

public:
    /* Наибольшее тело запроса, байт. */
    static constexpr int kMaxBody = 1024 * 1024;

    explicit McpServer(CaptureQuery *query, QObject *parent = nullptr);
    ~McpServer() override;

    /* Начинает слушать localhost; port == 0 - порт выбирает система. */
    bool listen(quint16 port, QString *error = nullptr);
    void close();
    bool isListening() const { return m_server.isListening(); }

    /* Порт, на котором слушает сервер (выбранный системой при port == 0); 0, если не слушает. */
    quint16 port() const { return m_server.isListening() ? m_server.serverPort() : 0; }

signals:
    /* Обработан запрос: tool - имя вызванного инструмента, у служебных запросов пусто. */
    void requestHandled(const QString &tool);

private:
    struct Connection {
        QByteArray buffer;
        bool discarding = false; // после ответа с закрытием входящее выбрасывается, пока клиент не уйдёт
        bool continueSent = false; // на текущий запрос уже отправлено 100 Continue
    };

    void onNewConnection();
    void onReadyRead(QTcpSocket *socket);
    void processBuffer(QTcpSocket *socket);

    /* Ответ на запрос с разобранной головой. Возвращает false, если соединение надо закрыть. */
    bool handleRequest(QTcpSocket *socket, const QByteArray &method, const QString &path,
                       const QHash<QByteArray, QByteArray> &headers, const QByteArray &body, bool keepAlive);

    void respond(QTcpSocket *socket, int status, const QByteArray &body, bool keepAlive,
                 const QByteArray &extraHeaders = QByteArray());
    void respondError(QTcpSocket *socket, int status, int code, const QString &message, bool keepAlive,
                      const QByteArray &extraHeaders = QByteArray());

    /* Одно сообщение JSON-RPC; пустой объект - ответа нет (уведомление). */
    QJsonObject handleMessage(const QJsonValue &message, QString *tool, bool *valid);

    QJsonObject handleInitialize(const QJsonObject &params, const QJsonValue &id);
    QJsonObject handleToolCall(const QJsonObject &params, const QJsonValue &id, QString *tool);

    CaptureQuery *m_query;
    QTcpServer m_server;
    QHash<QTcpSocket *, Connection> m_connections;
};

} // namespace um
