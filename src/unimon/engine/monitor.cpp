#include "unimon/engine/monitor.h"

#include "unimon/core/ingest.h"
#include "unimon/io/adapterwatcher.h"
#include "unimon/io/archivewriter.h"
#include "unimon/io/serialsource.h"
#include "unimon/io/udpsource.h"

#include <QDateTime>
#include <QTimer>

#include <algorithm>
#include <vector>

namespace um {

namespace {

/*
 * Хосту нужно только текущее значение, поэтому история в мониторе короткая:
 * последний отсчёт каждого сигнала реестр не выбрасывает никогда, а остальное
 * держится в пределах ~5 МБ. Полная история - в файле архива.
 */
constexpr quint64 kLiveHistoryBudget = 200000;

constexpr int kDefaultIntervalMs = 50;
constexpr TimeUs kDefaultLinkTimeoutUs = 3000000;

} // namespace

/*
 * Поток разбора: конвейер приёма, реестр и сравнение с тем, что уже сообщено
 * хосту. Раз в шаг обновления собирает изменения в Delta и отправляет монитору в
 * его поток. Обычный QObject без своих сигналов: команды приходят лямбдами.
 */
class MonitorCore : public QObject
{
public:
    MonitorCore(Monitor *owner, const TimeUs origin, const qint64 originWallMs)
        : m_owner(owner),
          m_registry(new Registry(this)),
          m_ingest(new Ingest(m_registry, this)),
          m_timer(new QTimer(this)),
          m_originWallMs(originWallMs)
    {
        m_registry->setHistoryBudget(kLiveHistoryBudget);
        m_registry->startClock(origin);
        m_registry->setOriginWallMs(originWallMs);
        m_ingest->setOrigin(origin);

        connect(m_ingest, &Ingest::schemaBound, this, &MonitorCore::onSchemaBound);
        connect(m_registry, &Registry::deviceRestarted, this, &MonitorCore::onRestarted);
        connect(m_timer, &QTimer::timeout, this, &MonitorCore::tick);

        m_timer->setInterval(kDefaultIntervalMs);
    }

    void start() { m_timer->start(); }

    void onDatagrams(const QVector<um::Datagram> &batch) { m_ingest->onDatagrams(batch); }

    void setIntervalMs(const int ms) { m_timer->setInterval(ms); }
    void setLinkTimeout(const TimeUs us) { m_timeout = us; }

    void setDeviceLinkTimeout(const QString &device, const TimeUs us)
    {
        if (us > 0) {
            m_deviceTimeout.insert(device, us);
        } else {
            m_deviceTimeout.remove(device);
        }
    }

private:
    void onSchemaBound(const int deviceId, const QVector<int> &bound)
    {
        const DeviceInfo &device = m_registry->device(deviceId);

        for (const int groupId : device.groupIds) {
            for (const int id : m_registry->group(groupId).signalIds) {
                grow(id);

                const bool want = std::binary_search(bound.begin(), bound.end(), id);
                const QString &path = m_registry->signal(id).path;

                if (want && !m_present[static_cast<size_t>(id)]) {
                    m_present[static_cast<size_t>(id)] = 1;
                    m_seen[static_cast<size_t>(id)] = 0; // значение, если уже есть, уйдёт вместе с появлением
                    m_removed.removeAll(path);
                    m_added.append(path);
                } else if (!want && m_present[static_cast<size_t>(id)]) {
                    m_present[static_cast<size_t>(id)] = 0;
                    m_added.removeAll(path);
                    m_removed.append(path);
                }
            }
        }
    }

    void onRestarted(const int deviceId)
    {
        const DeviceInfo &device = m_registry->device(deviceId);

        m_restarts.append({device.name, device.clock.lastPc()});
    }

    void grow(const int id)
    {
        if (static_cast<size_t>(id) >= m_present.size()) {
            m_present.resize(static_cast<size_t>(id) + 1, 0);
            m_seen.resize(static_cast<size_t>(id) + 1, 0);
        }
    }

    TimeUs timeoutFor(const QString &device) const { return m_deviceTimeout.value(device, m_timeout); }

    void tick()
    {
        StateView::Delta delta;
        const TimeUs now = m_registry->now();
        const quint64 revision = m_registry->revision();
        const bool dataChanged = (revision != m_revision);
        bool devicesChanged = dataChanged;

        m_revision = revision;

        const int deviceCount = m_registry->deviceCount();

        if (deviceCount > m_links.size()) {
            m_links.resize(deviceCount);
            devicesChanged = true;
        }

        for (int id = 0; id < deviceCount; id++) {
            const DeviceInfo &d = m_registry->device(id);
            LinkState link = LinkState::Unknown;

            if (d.stats.packets > 0) {
                link = (now - d.clock.lastPc() > timeoutFor(d.name)) ? LinkState::Silent : LinkState::Live;
            }

            if (link != m_links[id]) {
                m_links[id] = link;
                devicesChanged = true;
            }
        }

        if (devicesChanged) {
            for (int id = 0; id < deviceCount; id++) {
                const DeviceInfo &d = m_registry->device(id);
                DeviceState state;

                state.name = d.name;
                state.origin = d.origin;
                state.link = m_links[id];
                state.restarts = d.clock.restarts();
                state.packets = d.stats.packets;
                state.lostPackets = d.stats.lostPackets;
                state.lastSeenUs = (d.stats.packets > 0) ? d.clock.lastPc() : -1;
                delta.devices.append(state);
            }
        }

        delta.added = m_added;
        delta.removed = m_removed;
        m_added.clear();
        m_removed.clear();

        if (dataChanged || !delta.added.isEmpty()) {
            for (size_t id = 0; id < m_present.size(); id++) {
                if (!m_present[id]) {
                    continue;
                }

                const SignalInfo &signal = m_registry->signal(static_cast<int>(id));
                const quint64 stored = signal.series.stored();

                if (stored == m_seen[id] || signal.series.isEmpty()) {
                    continue;
                }

                m_seen[id] = stored;
                delta.values.append(StateView::makeValue(signal, signal.series.size() - 1, m_originWallMs));
            }
        }

        delta.restarts = m_restarts;
        m_restarts.clear();

        if (delta.isEmpty()) {
            return;
        }

        Monitor *owner = m_owner;

        QMetaObject::invokeMethod(owner, [owner, delta] { owner->applyDelta(delta); }, Qt::QueuedConnection);
    }

    Monitor *m_owner;
    Registry *m_registry;
    Ingest *m_ingest;
    QTimer *m_timer;
    qint64 m_originWallMs;

    TimeUs m_timeout = kDefaultLinkTimeoutUs;
    QHash<QString, TimeUs> m_deviceTimeout;

    quint64 m_revision = 0;
    std::vector<char> m_present;  // сигнал есть в текущей схеме устройства и сообщён хосту
    std::vector<quint64> m_seen;  // SignalSeries::stored() на момент последнего сообщения
    QVector<LinkState> m_links;   // по номеру устройства
    QStringList m_added;
    QStringList m_removed;
    QVector<QPair<QString, TimeUs>> m_restarts;
};

Monitor::Monitor(QObject *parent)
    : StateView(parent),
      m_udp(new UdpSource),
      m_hsr(new HsrSource),
      m_serial(new SerialSource),
      m_archive(new ArchiveWriter)
{
    registerDatagramTypes();
    qRegisterMetaType<um::SourceKind>("um::SourceKind");

    m_origin = monoNowUs();

    const qint64 originWallMs = QDateTime::currentMSecsSinceEpoch();

    clearState(originWallMs);

    m_core = new MonitorCore(this, m_origin, originWallMs);

    m_ioThread.setObjectName(QStringLiteral("unimon-io"));
    m_coreThread.setObjectName(QStringLiteral("unimon-ingest"));

    for (QObject *o : {static_cast<QObject *>(m_udp), static_cast<QObject *>(m_hsr), static_cast<QObject *>(m_serial),
                       static_cast<QObject *>(m_archive)}) {
        o->moveToThread(&m_ioThread);
        connect(&m_ioThread, &QThread::finished, o, &QObject::deleteLater);
    }

    m_core->moveToThread(&m_coreThread);
    connect(&m_coreThread, &QThread::finished, m_core, &QObject::deleteLater);

    /* Архив стоит в потоке источников и получает датаграммы раньше разбора. */
    connect(m_udp, &UdpSource::datagrams, m_archive, &ArchiveWriter::write);
    connect(m_hsr, &HsrSource::datagrams, m_archive, &ArchiveWriter::write);
    connect(m_serial, &SerialSource::datagrams, m_archive, &ArchiveWriter::write);
    connect(m_udp, &UdpSource::datagrams, m_core, &MonitorCore::onDatagrams);
    connect(m_hsr, &HsrSource::datagrams, m_core, &MonitorCore::onDatagrams);
    connect(m_serial, &SerialSource::datagrams, m_core, &MonitorCore::onDatagrams);

    connect(m_udp, &UdpSource::stateChanged, this, [this](const bool listening, const quint16 port, const QString &error) {
        emit sourceStateChanged(SourceKind::Udp, QString::number(port), listening, error);
    });
    connect(m_hsr, &HsrSource::adapterStateChanged, this, [this](const QString &id, const bool open, const QString &error) {
        emit sourceStateChanged(SourceKind::Hsr, id, open, error);
    });
    connect(m_serial, &SerialSource::portStateChanged, this,
            [this](const QString &port, const bool open, const QString &error) {
                emit sourceStateChanged(SourceKind::Serial, port, open, error);
            });
    connect(m_serial, &SerialSource::portStats, this, &Monitor::serialStats);
    connect(m_archive, &ArchiveWriter::stateChanged, this,
            [this](const bool recording, const QString &path, const QString &error) {
                /* Закрытие прежнего файла приходит уже после того, как начат следующий. */
                if (!recording && path == m_archivePath) {
                    m_archivePath.clear();
                }

                emit archiveStateChanged(recording, path, error);
            });

    m_ioThread.start();
    m_coreThread.start();

    core([this] { m_core->start(); });
}

Monitor::~Monitor()
{
    delete m_adapterWatcher;
    delete m_portWatcher;

    /* Сокеты, захват, порты и файл закрываются в своём потоке; дожидаемся этого. */
    io([this] {
        m_udp->stop();
        m_hsr->closeAll();
        m_serial->closeAll();
        m_archive->close();
    });

    m_ioThread.quit();
    m_ioThread.wait();
    m_coreThread.quit();
    m_coreThread.wait();
}

/* Выполняет f в потоке ввода-вывода и дожидается конца. */
template <class F>
void Monitor::io(F &&f) const
{
    QMetaObject::invokeMethod(m_archive, std::forward<F>(f), Qt::BlockingQueuedConnection);
}

/* Отправляет f в поток разбора, не дожидаясь. */
template <class F>
void Monitor::core(F &&f)
{
    QMetaObject::invokeMethod(m_core, std::forward<F>(f), Qt::QueuedConnection);
}

void Monitor::openUdp(const quint16 port)
{
    UdpSource *udp = m_udp;

    QMetaObject::invokeMethod(udp, [udp, port] { udp->start(port); }, Qt::QueuedConnection);
}

void Monitor::closeUdp()
{
    UdpSource *udp = m_udp;

    QMetaObject::invokeMethod(udp, [udp] { udp->stop(); }, Qt::QueuedConnection);
}

void Monitor::setHsrUdpPort(const quint16 port)
{
    HsrSource *hsr = m_hsr;

    QMetaObject::invokeMethod(hsr, [hsr, port] { hsr->setPort(port); }, Qt::QueuedConnection);
}

void Monitor::openAdapter(const QString &id, const QString &description)
{
    HsrSource *hsr = m_hsr;
    const QString label = description.isEmpty() ? id : description;

    QMetaObject::invokeMethod(hsr, [hsr, id, label] { hsr->openAdapter(id, label); }, Qt::QueuedConnection);
}

void Monitor::closeAdapter(const QString &id)
{
    HsrSource *hsr = m_hsr;

    QMetaObject::invokeMethod(hsr, [hsr, id] { hsr->closeAdapter(id); }, Qt::QueuedConnection);
}

void Monitor::openSerial(const QString &port, const int baud)
{
    SerialSource *serial = m_serial;

    QMetaObject::invokeMethod(serial, [serial, port, baud] { serial->openPort(port, baud); }, Qt::QueuedConnection);
}

void Monitor::closeSerial(const QString &port)
{
    SerialSource *serial = m_serial;

    QMetaObject::invokeMethod(serial, [serial, port] { serial->closePort(port); }, Qt::QueuedConnection);
}

void Monitor::closeAllSources()
{
    UdpSource *udp = m_udp;
    HsrSource *hsr = m_hsr;
    SerialSource *serial = m_serial;

    QMetaObject::invokeMethod(
        udp,
        [udp, hsr, serial] {
            udp->stop();
            hsr->closeAll();
            serial->closeAll();
        },
        Qt::QueuedConnection);
}

void Monitor::feed(const QByteArray &payload, const quint32 srcIp, const quint16 srcPort, const quint16 dstPort,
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
    ArchiveWriter *archive = m_archive;
    MonitorCore *core = m_core;

    /* Через поток ввода-вывода: в архив и в разбор - тем же порядком, что от источников. */
    QMetaObject::invokeMethod(
        archive,
        [archive, core, batch] {
            archive->write(batch);
            QMetaObject::invokeMethod(core, [core, batch] { core->onDatagrams(batch); }, Qt::QueuedConnection);
        },
        Qt::QueuedConnection);
}

QVector<NetAdapter> Monitor::availableAdapters(QString *error)
{
    return HsrSource::listAdapters(error);
}

QVector<NetAdapter> Monitor::availableSerialPorts(QString *error)
{
    return SerialSource::listPorts(error);
}

void Monitor::watchInterfaces(const bool on)
{
    if (!on) {
        delete m_adapterWatcher;
        delete m_portWatcher;
        m_adapterWatcher = nullptr;
        m_portWatcher = nullptr;

        return;
    }

    if (m_adapterWatcher) {
        return;
    }

    m_adapterWatcher = new AdapterWatcher(this);
    connect(m_adapterWatcher, &AdapterWatcher::adaptersChanged, this, &Monitor::adaptersChanged);
    m_adapterWatcher->start();

    m_portWatcher = new AdapterWatcher(this);
    m_portWatcher->setLister([](QString *error) { return SerialSource::listPorts(error); });
    connect(m_portWatcher, &AdapterWatcher::adaptersChanged, this, &Monitor::serialPortsChanged);
    m_portWatcher->start();
}

bool Monitor::startArchive(const QString &path, QString *error)
{
    if (path.isEmpty()) {
        stopArchive();
        return true;
    }

    bool ok = false;
    QString text;

    io([&] { ok = m_archive->open(path, monoNowUs(), &text); });

    m_archivePath = ok ? path : QString();

    if (!ok && error) {
        *error = text;
    }

    return ok;
}

void Monitor::stopArchive()
{
    io([this] { m_archive->close(); });

    m_archivePath.clear();
}

qint64 Monitor::archiveSize() const
{
    qint64 size = -1;

    io([&] { size = m_archive->size(); });

    return size;
}

int Monitor::addMark(const QString &text, const QString &signal, QString *error)
{
    return addMarkImpl(0, 0, false, text, signal, error);
}

int Monitor::addMarkAt(const qint64 wallMs, const QString &text, const QString &signal, QString *error)
{
    return addMarkImpl(wallMs, wallMs, false, text, signal, error);
}

int Monitor::addIntervalMark(const qint64 startWallMs, const qint64 endWallMs, const QString &text,
                             const QString &signal, QString *error)
{
    return addMarkImpl(startWallMs, endWallMs, true, text, signal, error);
}

int Monitor::addMarkImpl(const qint64 startWallMs, const qint64 endWallMs, const bool interval, const QString &text,
                         const QString &signal, QString *error)
{
    int id = 0;
    QString message;

    io([&] {
        if (!m_archive->isRecording()) {
            message = QStringLiteral("архив не пишется");
            return;
        }

        Mark mark;

        mark.interval = interval;
        mark.text = text;
        mark.signal = signal;

        /* Метка "сейчас" - по монотонным часам, точно; с заданным временем - по календарю. */
        if (startWallMs == 0) {
            mark.start = monoNowUs() - m_archive->startMono();
            mark.end = mark.start;
        } else {
            mark.start = (startWallMs - m_archive->startWallMs()) * 1000;
            mark.end = (endWallMs - m_archive->startWallMs()) * 1000;
        }

        if (qMin(mark.start, mark.end) < 0) {
            message = QStringLiteral("время метки раньше начала файла архива");
            return;
        }

        id = m_archive->addMark(mark, &message);
    });

    if (id == 0 && error) {
        *error = message;
    }

    return id;
}

bool Monitor::setArchiveNote(const QString &note, QString *error)
{
    bool ok = false;
    QString message;

    io([&] { ok = m_archive->setNote(note, &message); });

    if (!ok && error) {
        *error = message;
    }

    return ok;
}

void Monitor::setUpdateRateHz(const int hz)
{
    const int ms = 1000 / qBound(1, hz, 100);

    core([this, ms] { m_core->setIntervalMs(ms); });
}

void Monitor::setLinkTimeoutMs(const int ms)
{
    const TimeUs us = static_cast<TimeUs>(qMax(1, ms)) * 1000;

    core([this, us] { m_core->setLinkTimeout(us); });
}

void Monitor::setDeviceLinkTimeoutMs(const QString &device, const int ms)
{
    const TimeUs us = static_cast<TimeUs>(ms) * 1000;

    core([this, device, us] { m_core->setDeviceLinkTimeout(device, us); });
}

TimeUs Monitor::now() const
{
    return monoNowUs() - m_origin;
}

} // namespace um
