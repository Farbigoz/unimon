#include "unimon/io/sourceset.h"

#include "unimon/io/archivewriter.h"
#include "unimon/io/hsrsource.h"
#include "unimon/io/serialsource.h"
#include "unimon/io/udpsource.h"

namespace um {

SourceSet::SourceSet(QObject *parent)
    : QObject(parent),
      m_relay(new QObject),
      m_udp(new UdpSource),
      m_hsr(new HsrSource),
      m_serial(new SerialSource),
      m_writer(new ArchiveWriter)
{
    registerDatagramTypes();
    qRegisterMetaType<um::SourceKind>("um::SourceKind");

    m_thread.setObjectName(QStringLiteral("unimon-io"));

    for (QObject *o : {m_relay, static_cast<QObject *>(m_udp), static_cast<QObject *>(m_hsr),
                       static_cast<QObject *>(m_serial), static_cast<QObject *>(m_writer)}) {
        o->moveToThread(&m_thread);
        connect(&m_thread, &QThread::finished, o, &QObject::deleteLater);
    }

    /* Пачки источников разводятся прямо в потоке ввода-вывода: сначала запись, потом остальные. */
    const auto relay = [this](const QVector<um::Datagram> &batch) { route(batch); };

    connect(m_udp, &UdpSource::datagrams, m_relay, relay, Qt::DirectConnection);
    connect(m_hsr, &HsrSource::datagrams, m_relay, relay, Qt::DirectConnection);
    connect(m_serial, &SerialSource::datagrams, m_relay, relay, Qt::DirectConnection);

    connect(m_udp, &UdpSource::stateChanged, this, &SourceSet::udpStateChanged);
    connect(m_hsr, &HsrSource::adapterStateChanged, this, &SourceSet::adapterStateChanged);
    connect(m_serial, &SerialSource::portStateChanged, this, &SourceSet::serialStateChanged);
    connect(m_serial, &SerialSource::portStats, this, &SourceSet::serialStats);

    connect(this, &SourceSet::udpStateChanged, this, [this](const bool listening, const quint16 port, const QString &error) {
        emit sourceStateChanged(SourceKind::Udp, QString::number(port), listening, error);
    });
    connect(this, &SourceSet::adapterStateChanged, this, [this](const QString &id, const bool open, const QString &error) {
        emit sourceStateChanged(SourceKind::Hsr, id, open, error);
    });
    connect(this, &SourceSet::serialStateChanged, this, [this](const QString &port, const bool open, const QString &error) {
        emit sourceStateChanged(SourceKind::Serial, port, open, error);
    });

    m_thread.start();
}

SourceSet::~SourceSet()
{
    /* Сокеты, захват, порты и файл закрываются в своём потоке; дожидаемся этого. */
    io([this] {
        m_udp->stop();
        m_hsr->closeAll();
        m_serial->closeAll();
        m_writer->close();
    });

    m_thread.quit();
    m_thread.wait();
}

template <class F>
void SourceSet::post(F &&f)
{
    QMetaObject::invokeMethod(m_relay, std::forward<F>(f), Qt::QueuedConnection);
}

void SourceSet::route(const QVector<um::Datagram> &batch)
{
    m_writer->write(batch);

    emit datagrams(batch);
}

void SourceSet::openUdp(const quint16 port)
{
    post([this, port] { m_udp->start(port); });
}

void SourceSet::closeUdp()
{
    post([this] { m_udp->stop(); });
}

void SourceSet::setHsrUdpPort(const quint16 port)
{
    post([this, port] { m_hsr->setPort(port); });
}

void SourceSet::openAdapter(const QString &id, const QString &description)
{
    post([this, id, description] { m_hsr->openAdapter(id, description); });
}

void SourceSet::closeAdapter(const QString &id)
{
    post([this, id] { m_hsr->closeAdapter(id); });
}

void SourceSet::openSerial(const QString &port, const int baud)
{
    post([this, port, baud] { m_serial->openPort(port, baud); });
}

void SourceSet::closeSerial(const QString &port)
{
    post([this, port] { m_serial->closePort(port); });
}

void SourceSet::closeAll()
{
    post([this] {
        m_udp->stop();
        m_hsr->closeAll();
        m_serial->closeAll();
    });
}

void SourceSet::feed(const QByteArray &payload, const quint32 srcIp, const quint16 srcPort, const quint16 dstPort,
                     const QString &source)
{
    Datagram d;

    d.pcUs = monoNowUs();
    d.source = source;
    d.srcIp = srcIp;
    d.srcPort = srcPort;
    d.dstPort = dstPort;
    d.payload = payload;

    const QVector<Datagram> batch{d};

    /* Через поток ввода-вывода: в запись и дальше - тем же порядком, что от источников. */
    post([this, batch] { route(batch); });
}

} // namespace um
