#include "unimon/io/hsrsource.h"

#include "unimon/io/pcapapi.h"

#ifdef Q_OS_WIN
#include <QWinEventNotifier>
#else
#include <QSocketNotifier>
#endif

namespace um {

namespace {

constexpr int kSnapLength = 65535;
constexpr int kMaxFramesPerRead = 2000;
constexpr unsigned kNetmaskUnknown = 0xFFFFFFFFu;

} // namespace

HsrSource::HsrSource(QObject *parent) : QObject(parent) {}

HsrSource::~HsrSource()
{
    for (Capture &c : m_captures) {
        destroyCapture(c);
    }
}

QVector<NetAdapter> HsrSource::listAdapters(QString *error)
{
    QVector<NetAdapter> out;
    const pcap::Api *p = pcap::api(error);

    if (!p) {
        return out;
    }

    pcap::Interface *all = nullptr;
    char errbuf[pcap::kErrorBufferSize] = {};

    if (p->findalldevs(&all, errbuf) != 0) {
        if (error) {
            *error = QString::fromLocal8Bit(errbuf);
        }

        return out;
    }

    for (const pcap::Interface *i = all; i; i = i->next) {
        if (i->flags & pcap::kInterfaceLoopback) {
            continue;
        }

        NetAdapter a;

        a.id = QString::fromLocal8Bit(i->name);
        a.description = i->description ? QString::fromLocal8Bit(i->description) : a.id;
        out.append(a);
    }

    p->freealldevs(all);

    return out;
}

void HsrSource::setPort(const quint16 port)
{
    m_port = port;
}

void HsrSource::openAdapter(const QString &id, const QString &description)
{
    if (m_captures.contains(id)) {
        return;
    }

    QString error;
    const pcap::Api *p = pcap::api(&error);

    if (!p) {
        emit adapterStateChanged(id, false, error);
        return;
    }

    char errbuf[pcap::kErrorBufferSize] = {};
    pcap::Handle *handle = p->create(id.toLocal8Bit().constData(), errbuf);

    if (!handle) {
        emit adapterStateChanged(id, false, QString::fromLocal8Bit(errbuf));
        return;
    }

    /* Немедленный режим: кадр отдаётся сразу, без накопления в буфере драйвера. */
    p->set_snaplen(handle, kSnapLength);
    p->set_promisc(handle, 1);
    p->set_timeout(handle, 1);
    p->set_immediate_mode(handle, 1);

    if (p->activate(handle) < 0) {
        error = QString::fromLocal8Bit(p->geterr(handle));
        p->close(handle);
        emit adapterStateChanged(id, false, error);
        return;
    }

    pcap::BpfProgram filter = {};

    if (p->compile(handle, &filter, "ether proto 0x892f", 1, kNetmaskUnknown) != 0
        || p->setfilter(handle, &filter) != 0) {
        error = QString::fromLocal8Bit(p->geterr(handle));
        p->close(handle);
        emit adapterStateChanged(id, false, error);
        return;
    }

    p->freecode(&filter);
    p->setnonblock(handle, 1, errbuf);

    Capture capture;

    capture.handle = handle;
    capture.label = QStringLiteral("hsr:") + description;

#ifdef Q_OS_WIN
    auto *notifier = new QWinEventNotifier(static_cast<HANDLE>(p->getevent(handle)), this);

    connect(notifier, &QWinEventNotifier::activated, this, [this, id] { readCapture(id); });
#else
    auto *notifier = new QSocketNotifier(p->get_selectable_fd(handle), QSocketNotifier::Read, this);

    connect(notifier, &QSocketNotifier::activated, this, [this, id] { readCapture(id); });
#endif

    capture.notifier = notifier;
    m_captures.insert(id, capture);

    emit adapterStateChanged(id, true, QString());
}

void HsrSource::closeAdapter(const QString &id)
{
    const auto it = m_captures.find(id);

    if (it == m_captures.end()) {
        return;
    }

    destroyCapture(it.value());
    m_captures.erase(it);

    emit adapterStateChanged(id, false, QString());
}

void HsrSource::closeAll()
{
    const QStringList ids = m_captures.keys();

    for (const QString &id : ids) {
        closeAdapter(id);
    }
}

void HsrSource::destroyCapture(Capture &capture)
{
    delete capture.notifier;
    capture.notifier = nullptr;

    if (capture.handle) {
        if (const pcap::Api *p = pcap::api()) {
            p->close(capture.handle);
        }

        capture.handle = nullptr;
    }
}

void HsrSource::readCapture(const QString &id)
{
    const auto it = m_captures.find(id);
    const pcap::Api *p = pcap::api();

    if (it == m_captures.end() || !p) {
        return;
    }

    const Capture &capture = it.value();
    const TimeUs now = monoNowUs();
    DatagramBatch batch;

    for (int frames = 0;; frames++) {
        /*
         * Через фильтр проходит весь трафик кольца, не только диагностика. Если
         * кадры идут быстрее, чем разбираются, цикл не должен держать поток:
         * отдаём накопленное и продолжаем со следующего оборота цикла событий.
         */
        if (frames >= kMaxFramesPerRead) {
            QMetaObject::invokeMethod(this, [this, id] { readCapture(id); }, Qt::QueuedConnection);
            break;
        }

        pcap::PacketHeader *header = nullptr;
        const unsigned char *data = nullptr;
        const int rc = p->next_ex(capture.handle, &header, &data);

        if (rc == 0) {
            break;
        }

        if (rc < 0) {
            const QString error = QString::fromLocal8Bit(p->geterr(capture.handle));

            if (!batch.isEmpty()) {
                emit datagrams(batch);
            }

            destroyCapture(it.value());
            m_captures.erase(it);

            emit adapterStateChanged(id, false, error);
            return;
        }

        hsr::UdpFrame frame;

        if (!hsr::parseUdpFrame(data, header->caplen, frame)) {
            continue;
        }

        if (frame.hasHsrTag && m_dedup.isDuplicate(frame.srcMac, frame.hsrSeq, now)) {
            continue;
        }

        if (m_port != 0 && frame.dstPort != m_port) {
            continue;
        }

        Datagram d;

        d.pcUs = now;
        d.source = capture.label;
        d.srcIp = frame.srcIp;
        d.srcPort = frame.srcPort;
        d.dstPort = frame.dstPort;
        d.payload = QByteArray(reinterpret_cast<const char *>(frame.payload), static_cast<int>(frame.payloadSize));

        batch.append(d);
    }

    if (!batch.isEmpty()) {
        emit datagrams(batch);
    }
}

} // namespace um
