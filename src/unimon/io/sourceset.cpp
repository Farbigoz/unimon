#include "unimon/io/sourceset.h"

#include "unimon/io/archivefolder.h"
#include "unimon/io/archivewriter.h"
#include "unimon/io/hsrsource.h"
#include "unimon/io/serialsource.h"
#include "unimon/io/udpsource.h"

#include <QTimer>

namespace um {

namespace {

/* Как часто пробовать открыть ждущий порт; карты - вдвое реже. */
constexpr int kReconnectIntervalMs = 1000;

} // namespace

SourceSet::SourceSet(QObject *parent)
    : QObject(parent),
      m_relay(new QObject),
      m_udp(new UdpSource),
      m_hsr(new HsrSource),
      m_serial(new SerialSource),
      m_writer(new ArchiveWriter),
      m_archive(new ArchiveFolder(m_writer)),
      m_retryTimer(new QTimer(m_relay))
{
    registerDatagramTypes();
    qRegisterMetaType<um::SourceKind>("um::SourceKind");

    m_thread.setObjectName(QStringLiteral("unimon-io"));

    /* Таймер - ребёнок опоры и уходит в поток ввода-вывода вместе с ней. */
    m_retryTimer->setInterval(kReconnectIntervalMs);
    connect(m_retryTimer, &QTimer::timeout, m_relay, [this] { retryWaiting(); });

    for (QObject *o : {m_relay, static_cast<QObject *>(m_udp), static_cast<QObject *>(m_hsr),
                       static_cast<QObject *>(m_serial), static_cast<QObject *>(m_writer),
                       static_cast<QObject *>(m_archive)}) {
        o->moveToThread(&m_thread);
        connect(&m_thread, &QThread::finished, o, &QObject::deleteLater);
    }

    /* Пачки источников разводятся прямо в потоке ввода-вывода: сначала запись, потом остальные. */
    const auto relay = [this](const QVector<um::Datagram> &batch) { route(batch); };

    connect(m_udp, &UdpSource::datagrams, m_relay, relay, Qt::DirectConnection);
    connect(m_hsr, &HsrSource::datagrams, m_relay, relay, Qt::DirectConnection);
    connect(m_serial, &SerialSource::datagrams, m_relay, relay, Qt::DirectConnection);

    connect(m_udp, &UdpSource::stateChanged, this, &SourceSet::udpStateChanged);
    connect(m_serial, &SerialSource::portStats, this, &SourceSet::serialStats);

    /* Состояния портов и карт сначала разбираются в потоке ввода-вывода: отказ может означать ожидание. */
    connect(m_hsr, &HsrSource::adapterStateChanged, m_relay,
            [this](const QString &id, const bool open, const QString &error) { onAdapterState(id, open, error); },
            Qt::DirectConnection);
    connect(m_serial, &SerialSource::portStateChanged, m_relay,
            [this](const QString &port, const bool open, const QString &error) { onSerialState(port, open, error); },
            Qt::DirectConnection);

    connect(this, &SourceSet::udpStateChanged, this, [this](const bool listening, const quint16 port, const QString &error) {
        emit sourceStateChanged(SourceKind::Udp, QString::number(port), listening, error);
    });
    connect(this, &SourceSet::adapterStateChanged, this, [this](const QString &id, const bool open, const QString &error) {
        emit sourceStateChanged(SourceKind::Hsr, id, open, error);
    });
    connect(this, &SourceSet::serialStateChanged, this, [this](const QString &port, const bool open, const QString &error) {
        emit sourceStateChanged(SourceKind::Serial, port, open, error);
    });
    connect(this, &SourceSet::adapterWaiting, this, [this](const QString &id, const QString &error) {
        emit sourceWaiting(SourceKind::Hsr, id, error);
    });
    connect(this, &SourceSet::serialWaiting, this, [this](const QString &port, const QString &error) {
        emit sourceWaiting(SourceKind::Serial, port, error);
    });

    m_thread.start();
}

SourceSet::~SourceSet()
{
    /* Сокеты, захват, порты и файл закрываются в своём потоке; дожидаемся этого. */
    io([this] {
        m_retryTimer->stop();
        closeAllNow();
        m_archive->close();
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
    /* Запись сама меняет часть архива между пачками. */
    m_archive->write(batch);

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
    post([this, id, description] { openAdapterNow(id, description); });
}

void SourceSet::closeAdapter(const QString &id)
{
    post([this, id] { closeAdapterNow(id); });
}

void SourceSet::openSerial(const QString &port, const int baud)
{
    post([this, port, baud] { openSerialNow(port, baud); });
}

void SourceSet::closeSerial(const QString &port)
{
    post([this, port] { closeSerialNow(port); });
}

void SourceSet::closeAll()
{
    post([this] { closeAllNow(); });
}

void SourceSet::setAutoReconnect(const bool on)
{
    m_autoReconnect = on;
    post([this, on] { setAutoReconnectNow(on); });
}

void SourceSet::setReconnectIntervalMs(const int ms)
{
    post([this, ms] { m_retryTimer->setInterval(qMax(1, ms)); });
}

void SourceSet::openAdapterNow(const QString &id, const QString &description)
{
    m_command = true;
    m_hsr->openAdapter(id, description);
    m_command = false;

    /* Ждущую карту команда открывает заново; не открылась - она больше не нужна. */
    if (m_hsr->isOpen(id)) {
        Wanted w;

        w.description = description;
        m_wantedAdapters.insert(id, w);
    } else {
        m_wantedAdapters.remove(id);
    }

    updateRetryTimer();
}

void SourceSet::closeAdapterNow(const QString &id)
{
    const bool waiting = isWaiting(SourceKind::Hsr, id);

    m_wantedAdapters.remove(id);

    if (waiting) {
        /* Самой карты нет: о закрытии сообщаем сами. */
        reportState(SourceKind::Hsr, id, false, QString());
    } else {
        m_command = true;
        m_hsr->closeAdapter(id);
        m_command = false;
    }

    updateRetryTimer();
}

void SourceSet::openSerialNow(const QString &port, const int baud)
{
    m_command = true;
    m_serial->openPort(port, baud);
    m_command = false;

    if (m_serial->isOpen(port)) {
        Wanted w;

        w.baud = baud;
        m_wantedSerial.insert(port, w);
    } else {
        m_wantedSerial.remove(port);
    }

    updateRetryTimer();
}

void SourceSet::closeSerialNow(const QString &port)
{
    const bool waiting = isWaiting(SourceKind::Serial, port);

    m_wantedSerial.remove(port);

    if (waiting) {
        reportState(SourceKind::Serial, port, false, QString());
    } else {
        m_command = true;
        m_serial->closePort(port);
        m_command = false;
    }

    updateRetryTimer();
}

void SourceSet::closeAllNow()
{
    m_udp->stop();

    const QStringList adapters = m_wantedAdapters.keys();
    const QStringList ports = m_wantedSerial.keys();

    for (const QString &id : adapters) {
        closeAdapterNow(id);
    }

    for (const QString &port : ports) {
        closeSerialNow(port);
    }

    /* Открытые в обход команд набора тоже закрываются. */
    m_command = true;
    m_hsr->closeAll();
    m_serial->closeAll();
    m_command = false;
}

void SourceSet::dropAdapterNow(const QString &id, const QString &error)
{
    if (!m_ioAutoReconnect || !m_wantedAdapters.contains(id)) {
        closeAdapterNow(id);
        return;
    }

    if (isWaiting(SourceKind::Hsr, id)) {
        return;
    }

    /* Карта закрывается молча: дальше она ждёт возвращения. */
    m_quiet = true;
    m_hsr->closeAdapter(id);
    m_quiet = false;

    lose(SourceKind::Hsr, id, error);
}

void SourceSet::dropSerialNow(const QString &port, const QString &error)
{
    if (!m_ioAutoReconnect || !m_wantedSerial.contains(port)) {
        closeSerialNow(port);
        return;
    }

    if (isWaiting(SourceKind::Serial, port)) {
        return;
    }

    m_quiet = true;
    m_serial->closePort(port);
    m_quiet = false;

    lose(SourceKind::Serial, port, error);
}

bool SourceSet::isWaiting(const SourceKind kind, const QString &id) const
{
    const QHash<QString, Wanted> &list = (kind == SourceKind::Hsr) ? m_wantedAdapters : m_wantedSerial;
    const auto it = list.constFind(id);

    return it != list.constEnd() && it->waiting;
}

void SourceSet::onAdapterState(const QString &id, const bool open, const QString &error)
{
    if (m_quiet) {
        return;
    }

    /* Нужная карта закрылась с ошибкой не по команде: отказала сама. */
    if (!m_command && !open && !error.isEmpty() && m_wantedAdapters.contains(id)) {
        lose(SourceKind::Hsr, id, error);
        return;
    }

    reportState(SourceKind::Hsr, id, open, error);
}

void SourceSet::onSerialState(const QString &port, const bool open, const QString &error)
{
    if (m_quiet) {
        return;
    }

    if (!m_command && !open && !error.isEmpty() && m_wantedSerial.contains(port)) {
        lose(SourceKind::Serial, port, error);
        return;
    }

    reportState(SourceKind::Serial, port, open, error);
}

void SourceSet::lose(const SourceKind kind, const QString &id, const QString &error)
{
    QHash<QString, Wanted> &list = wanted(kind);
    const auto it = list.find(id);

    if (it == list.end() || it->waiting) {
        return;
    }

    if (!m_ioAutoReconnect) {
        /* Как и без переподключения: источник закрыт с ошибкой и больше не нужен. */
        list.erase(it);
        reportState(kind, id, false, error);
        return;
    }

    it->waiting = true;
    it->error = error;
    reportWaiting(kind, id, error);
    updateRetryTimer();
}

void SourceSet::setAutoReconnectNow(const bool on)
{
    m_ioAutoReconnect = on;

    if (on) {
        return;
    }

    /* Ждать больше некому: ждущие источники закрываются с тем, с чем отказали. */
    for (const SourceKind kind : {SourceKind::Hsr, SourceKind::Serial}) {
        QHash<QString, Wanted> &list = wanted(kind);

        for (auto it = list.begin(); it != list.end();) {
            if (it->waiting) {
                reportState(kind, it.key(), false, it->error);
                it = list.erase(it);
            } else {
                ++it;
            }
        }
    }

    updateRetryTimer();
}

void SourceSet::retryWaiting()
{
    /* Порт, которого нет, отказывает сразу; карта через Npcap открывается дольше, её пробуем через раз. */
    const bool adapters = (++m_retryTick % 2) == 0;

    for (const SourceKind kind : {SourceKind::Serial, SourceKind::Hsr}) {
        if (kind == SourceKind::Hsr && !adapters) {
            continue;
        }

        QHash<QString, Wanted> &list = wanted(kind);
        const QStringList ids = list.keys();

        for (const QString &id : ids) {
            const auto it = list.constFind(id);

            if (it == list.constEnd() || !it->waiting) {
                continue;
            }

            const Wanted w = it.value();
            bool open = false;

            m_quiet = true;

            if (kind == SourceKind::Hsr) {
                m_hsr->openAdapter(id, w.description);
                open = m_hsr->isOpen(id);
            } else {
                m_serial->openPort(id, w.baud);
                open = m_serial->isOpen(id);
            }

            m_quiet = false;

            /* Неудачная попытка ничего не сообщает: об ожидании уже сказано. */
            const auto back = list.find(id);

            if (open && back != list.end()) {
                back->waiting = false;
                back->error.clear();
                reportState(kind, id, true, QString());
            }
        }
    }

    updateRetryTimer();
}

void SourceSet::updateRetryTimer()
{
    bool any = false;

    for (const SourceKind kind : {SourceKind::Hsr, SourceKind::Serial}) {
        for (const Wanted &w : std::as_const(wanted(kind))) {
            any = any || w.waiting;
        }
    }

    if (!any) {
        m_retryTimer->stop();
    } else if (!m_retryTimer->isActive()) {
        m_retryTick = 0;
        m_retryTimer->start();
    }
}

void SourceSet::reportState(const SourceKind kind, const QString &id, const bool open, const QString &error)
{
    QMetaObject::invokeMethod(
        this,
        [this, kind, id, open, error] {
            if (kind == SourceKind::Hsr) {
                emit adapterStateChanged(id, open, error);
            } else {
                emit serialStateChanged(id, open, error);
            }
        },
        Qt::QueuedConnection);
}

void SourceSet::reportWaiting(const SourceKind kind, const QString &id, const QString &error)
{
    QMetaObject::invokeMethod(
        this,
        [this, kind, id, error] {
            if (kind == SourceKind::Hsr) {
                emit adapterWaiting(id, error);
            } else {
                emit serialWaiting(id, error);
            }
        },
        Qt::QueuedConnection);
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
