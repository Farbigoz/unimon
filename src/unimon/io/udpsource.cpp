#include "unimon/io/udpsource.h"

#include <QNetworkDatagram>
#include <QUdpSocket>

namespace um {

UdpSource::UdpSource(QObject *parent) : QObject(parent) {}

void UdpSource::start(const quint16 port)
{
    auto *socket = new QUdpSocket(this);

    if (!socket->bind(QHostAddress::AnyIPv4, port, QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
        const QString error = socket->errorString();

        delete socket;

        /* Смена порта не удалась: прежний сокет продолжает слушать, приём не прерывается. */
        emit stateChanged(m_socket != nullptr, m_socket ? m_port : port, error);
        return;
    }

    delete m_socket;
    m_socket = socket;
    m_port = port;
    m_label = QStringLiteral("udp:%1").arg(port);

    connect(m_socket, &QUdpSocket::readyRead, this, &UdpSource::readPending);

    emit stateChanged(true, port, QString());
}

void UdpSource::stop()
{
    if (!m_socket) {
        return;
    }

    delete m_socket;
    m_socket = nullptr;

    emit stateChanged(false, m_port, QString());
}

void UdpSource::readPending()
{
    DatagramBatch batch;

    /* Одна метка на всё, что накопилось к пробуждению: точнее сокет не скажет. */
    const TimeUs now = monoNowUs();

    while (m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram in = m_socket->receiveDatagram();

        if (!in.isValid()) {
            continue;
        }

        Datagram d;

        d.pcUs = now;
        d.source = m_label;
        d.srcIp = in.senderAddress().toIPv4Address();
        d.srcPort = static_cast<quint16>(in.senderPort());
        d.dstPort = m_port;
        d.payload = in.data();

        batch.append(d);
    }

    if (!batch.isEmpty()) {
        emit datagrams(batch);
    }
}

} // namespace um
