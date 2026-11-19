#pragma once

/* Приём датаграмм обычным сокетом UDP. Живёт в потоке ввода-вывода. */

#include "unimon/core/datagram.h"

#include <QObject>

class QUdpSocket;

namespace um {

class UdpSource : public QObject
{
    Q_OBJECT

public:
    explicit UdpSource(QObject *parent = nullptr);

    bool isListening() const { return m_socket != nullptr; }

public slots:
    void start(quint16 port);
    void stop();

signals:
    void datagrams(const QVector<um::Datagram> &batch);

    /*
     * error пуст, если всё в порядке. listening вместе с error - не удалось
     * сменить порт: сокет слушает прежний порт port.
     */
    void stateChanged(bool listening, quint16 port, const QString &error);

private:
    void readPending();

    QUdpSocket *m_socket = nullptr;
    QString m_label;
    quint16 m_port = 0;
};

} // namespace um
