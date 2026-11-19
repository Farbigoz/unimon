#include "unimon/engine/monitor.h"

#include "unimon/core/ingest.h"
#include "unimon/io/adapterwatcher.h"
#include "unimon/io/archivefolder.h"
#include "unimon/io/archivewriter.h"
#include "unimon/io/serialsource.h"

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

Monitor::Monitor(QObject *parent) : StateView(parent), m_sources(new SourceSet)
{
    m_origin = monoNowUs();

    const qint64 originWallMs = QDateTime::currentMSecsSinceEpoch();

    clearState(originWallMs);

    m_core = new MonitorCore(this, m_origin, originWallMs);

    m_coreThread.setObjectName(QStringLiteral("unimon-ingest"));
    m_core->moveToThread(&m_coreThread);
    connect(&m_coreThread, &QThread::finished, m_core, &QObject::deleteLater);

    /* Пачка приходит в разбор уже записанной в архив. */
    connect(m_sources.get(), &SourceSet::datagrams, m_core, &MonitorCore::onDatagrams);

    connect(m_sources.get(), &SourceSet::sourceStateChanged, this, &Monitor::sourceStateChanged);
    connect(m_sources.get(), &SourceSet::sourceWaiting, this, &Monitor::sourceWaiting);
    connect(m_sources.get(), &SourceSet::serialStats, this, &Monitor::serialStats);
    connect(m_sources->archive(), &ArchiveFolder::stateChanged, this,
            [this](const bool recording, const QString &path, const QString &error) {
                /* Закрытие прежнего файла приходит уже после того, как начат следующий. */
                if (recording && !m_archiveFolder.isEmpty()) {
                    m_archivePath = path; // следующая часть папки
                } else if (!recording && !error.isEmpty()) {
                    m_archivePath.clear(); // запись оборвалась; в папку она тоже больше не идёт
                    m_archiveFolder.clear();
                } else if (!recording && path == m_archivePath) {
                    m_archivePath.clear();
                }

                emit archiveStateChanged(recording, path, error);
            });

    ArchiveFolder *archive = m_sources->archive();

    connect(archive, &ArchiveFolder::partStarted, this, [this](const QString &path, qint64) { emit archivePartStarted(path); });
    connect(archive, &ArchiveFolder::partClosed, this, &Monitor::archivePartClosed);
    connect(archive, &ArchiveFolder::partDeleted, this, &Monitor::archivePartDeleted);
    connect(archive, &ArchiveFolder::spaceLow, this, &Monitor::archiveSpaceLow);
    connect(archive, &ArchiveFolder::partIndexed, this, &Monitor::archivePartIndexed);

    /* Закрытые части и файлы архива индексируются в фоне: архив за месяцы читается по участкам. */
    m_sources->io([archive] { archive->setIndexing(true, true); });

    m_coreThread.start();

    core([this] { m_core->start(); });
}

Monitor::~Monitor()
{
    delete m_adapterWatcher;
    delete m_portWatcher;

    /* Сначала источники и архив: после них в разбор больше ничего не придёт. */
    m_sources.reset();

    m_coreThread.quit();
    m_coreThread.wait();
}

/* Отправляет f в поток разбора, не дожидаясь. */
template <class F>
void Monitor::core(F &&f)
{
    QMetaObject::invokeMethod(m_core, std::forward<F>(f), Qt::QueuedConnection);
}

void Monitor::openUdp(const quint16 port)
{
    m_sources->openUdp(port);
}

void Monitor::closeUdp()
{
    m_sources->closeUdp();
}

void Monitor::setHsrUdpPort(const quint16 port)
{
    m_sources->setHsrUdpPort(port);
}

void Monitor::openAdapter(const QString &id, const QString &description)
{
    m_sources->openAdapter(id, description.isEmpty() ? id : description);
}

void Monitor::closeAdapter(const QString &id)
{
    m_sources->closeAdapter(id);
}

void Monitor::openSerial(const QString &port, const int baud)
{
    m_sources->openSerial(port, baud);
}

void Monitor::closeSerial(const QString &port)
{
    m_sources->closeSerial(port);
}

void Monitor::closeAllSources()
{
    m_sources->closeAll();
}

void Monitor::setAutoReconnect(const bool on)
{
    m_sources->setAutoReconnect(on);
}

bool Monitor::autoReconnect() const
{
    return m_sources->autoReconnect();
}

SerialSource *Monitor::serialSource() const
{
    return m_sources->serial();
}

void Monitor::feed(const QByteArray &payload, const quint32 srcIp, const quint16 srcPort, const quint16 dstPort,
                   const QString &source)
{
    m_sources->feed(payload, srcIp, srcPort, dstPort, source);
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

    m_sources->io([&] { ok = m_sources->archive()->openFile(path, monoNowUs(), &text); });

    m_archivePath = ok ? path : QString();
    m_archiveFolder.clear();

    if (!ok && error) {
        *error = text;
    }

    return ok;
}

bool Monitor::startArchiveFolder(const ArchiveFolderOptions &options, QString *error)
{
    bool ok = false;
    QString text;
    ArchiveStatus status;

    m_sources->io([&] {
        ok = m_sources->archive()->start(options, monoNowUs(), &text);
        status = m_sources->archive()->status();
    });

    m_archivePath = ok ? status.file : QString();
    m_archiveFolder = ok ? status.folder : QString();

    if (!ok && error) {
        *error = text;
    }

    return ok;
}

void Monitor::stopArchive()
{
    m_sources->io([this] { m_sources->archive()->close(); });

    m_archivePath.clear();
    m_archiveFolder.clear();
}

QStringList Monitor::archiveParts() const
{
    QStringList parts;

    m_sources->io([&] { parts = m_sources->archive()->parts(); });

    return parts;
}

ArchiveStatus Monitor::archiveStatus() const
{
    ArchiveStatus status;

    m_sources->io([&] { status = m_sources->archive()->status(); });

    return status;
}

void Monitor::setArchiveSpaceGuard(const qint64 minFreeBytes, const qint64 warnFreeBytes)
{
    m_sources->io([&] { m_sources->archive()->setSpaceLimits(minFreeBytes, warnFreeBytes); });
}

void Monitor::configureArchive(const std::function<void(ArchiveFolder *)> &f)
{
    m_sources->io([&] { f(m_sources->archive()); });
}

qint64 Monitor::archiveSize() const
{
    qint64 size = -1;

    m_sources->io([&] { size = m_sources->writer()->size(); });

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

    m_sources->io([&] {
        ArchiveWriter *archive = m_sources->writer();

        if (!archive->isRecording()) {
            message = QStringLiteral("архив не пишется");
            return;
        }

        Mark mark;

        mark.interval = interval;
        mark.text = text;
        mark.signal = signal;

        /* Метка "сейчас" - по монотонным часам, точно; с заданным временем - по календарю. */
        if (startWallMs == 0) {
            mark.start = monoNowUs() - archive->startMono();
            mark.end = mark.start;
        } else {
            mark.start = (startWallMs - archive->startWallMs()) * 1000;
            mark.end = (endWallMs - archive->startWallMs()) * 1000;
        }

        if (qMin(mark.start, mark.end) < 0) {
            message = QStringLiteral("время метки раньше начала файла архива");
            return;
        }

        id = archive->addMark(mark, &message);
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

    m_sources->io([&] { ok = m_sources->archive()->setNote(note, &message); });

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
