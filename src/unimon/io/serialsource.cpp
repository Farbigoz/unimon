#include "unimon/io/serialsource.h"

#include "unimon/proto/udiagrx.h"

#include <QCollator>
#include <QIODevice>
#include <QSerialPort>
#include <QSerialPortInfo>
#include <QTimer>

#include <algorithm>
#include <utility>

namespace um {

/* Один открытый порт: устройство, свой декодер потока и счёт. */
struct SerialSource::Port {
    QIODevice *device = nullptr;
    udiagrx::FrameDecoder decoder;

    quint64 bytes = 0;
    quint64 messages = 0;

    /* Что уже сообщено наружу: по разнице узнаём, менялся ли счёт. */
    quint64 reportedBytes = 0;
    quint64 reportedMessages = 0;
    quint64 reportedBad = 0;
};

namespace {

/* Открывает QSerialPort: только чтение, 8N1, без управления потоком. */
QIODevice *openSerialPort(const QString &name, const int baud, QString *error)
{
    auto *serial = new QSerialPort;

    serial->setPortName(name);
    serial->setBaudRate(baud);
    serial->setDataBits(QSerialPort::Data8);
    serial->setParity(QSerialPort::NoParity);
    serial->setStopBits(QSerialPort::OneStop);
    serial->setFlowControl(QSerialPort::NoFlowControl);

    if (!serial->open(QIODevice::ReadOnly)) {
        if (error) {
            *error = serial->errorString();
        }

        delete serial;
        return nullptr;
    }

    return serial;
}

} // namespace

SerialSource::SerialSource(QObject *parent) : QObject(parent) {}

SerialSource::~SerialSource()
{
    /* Без сигналов и без цикла событий: устройства удаляем сразу. */
    for (Port *port : std::as_const(m_ports)) {
        port->device->disconnect(this);

        if (port->device->isOpen()) {
            port->device->close();
        }

        delete port->device;
        delete port;
    }

    m_ports.clear();
}

void SerialSource::setOpener(Opener opener)
{
    m_opener = std::move(opener);
}

QVector<NetAdapter> SerialSource::listPorts(QString *error)
{
    if (error) {
        error->clear();
    }

    QVector<NetAdapter> result;

    const auto infos = QSerialPortInfo::availablePorts();

    for (const QSerialPortInfo &info : infos) {
        NetAdapter adapter;

        adapter.id = info.portName();
        adapter.description = adapter.id;

        const QString description = info.description().trimmed();
        const QString manufacturer = info.manufacturer().trimmed();

        if (!description.isEmpty()) {
            adapter.description += QStringLiteral(" — ") + description;
        }

        if (!manufacturer.isEmpty()) {
            adapter.description += QStringLiteral(" (") + manufacturer + QLatin1Char(')');
        }

        result.append(adapter);
    }

    /* Естественный порядок: COM3 раньше COM10. */
    QCollator collator;

    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);

    std::stable_sort(result.begin(), result.end(), [&collator](const NetAdapter &a, const NetAdapter &b) {
        return collator.compare(a.id, b.id) < 0;
    });

    return result;
}

bool SerialSource::isOpen(const QString &port) const
{
    return m_ports.contains(port);
}

void SerialSource::setStatsIntervalMs(const int ms)
{
    m_statsIntervalMs = ms;
}

void SerialSource::openPort(const QString &port, const int baud)
{
    /* Порт открыт - закрываем: скорость могла смениться. Сообщений о закрытии не шлём, будет об открытии. */
    if (Port *old = m_ports.take(port)) {
        reportPort(port, old);
        destroyPort(old);
    }

    QString error;
    QIODevice *device = m_opener ? m_opener(port, baud, &error) : openSerialPort(port, baud, &error);

    if (!device) {
        if (error.isEmpty()) {
            error = QStringLiteral("не удалось открыть порт");
        }

        if (m_ports.isEmpty() && m_statsTimer) {
            m_statsTimer->stop();
        }

        emit portStateChanged(port, false, error);
        return;
    }

    auto *state = new Port;

    state->device = device;
    m_ports.insert(port, state);

    connect(device, &QIODevice::readyRead, this, [this, port]() { readPort(port); });
    connect(device, &QIODevice::aboutToClose, this, [this, port]() {
        failPort(port, QStringLiteral("порт отключён: устройство закрылось"));
    });
    connect(device, &QIODevice::readChannelFinished, this, [this, port]() {
        failPort(port, QStringLiteral("порт отключён: поток данных оборвался"));
    });

    if (auto *serial = qobject_cast<QSerialPort *>(device)) {
        connect(serial, &QSerialPort::errorOccurred, this, [this, port, serial](QSerialPort::SerialPortError e) {
            /*
             * После любой настоящей ошибки порт на Windows больше не читает, а код
             * ошибки при выдернутом переходнике зависит от драйвера (бывает и
             * UnknownError). Поэтому отказом считается всё, кроме "ошибки нет".
             */
            switch (e) {
            case QSerialPort::NoError:
            case QSerialPort::TimeoutError:
            case QSerialPort::NotOpenError:
                break;
            default:
                failPort(port, QStringLiteral("порт отключён: ") + serial->errorString());
                break;
            }
        });
    }

    if (!m_statsTimer) {
        m_statsTimer = new QTimer(this);
        connect(m_statsTimer, &QTimer::timeout, this, &SerialSource::reportStats);
    }

    if (!m_statsTimer->isActive()) {
        m_statsTimer->start(m_statsIntervalMs);
    }

    emit portStateChanged(port, true, QString());

    /* В устройстве уже могли лежать данные (readyRead был до подключения). */
    if (device->bytesAvailable() > 0) {
        readPort(port);
    }
}

void SerialSource::closePort(const QString &port)
{
    Port *state = m_ports.take(port);

    if (!state) {
        return;
    }

    reportPort(port, state);
    destroyPort(state);

    if (m_ports.isEmpty() && m_statsTimer) {
        m_statsTimer->stop();
    }

    emit portStateChanged(port, false, QString());
}

void SerialSource::closeAll()
{
    const QStringList names = m_ports.keys();

    for (const QString &name : names) {
        closePort(name);
    }
}

void SerialSource::readPort(const QString &port)
{
    Port *state = m_ports.value(port, nullptr);

    if (!state) {
        return;
    }

    const QByteArray data = state->device->readAll();

    if (data.isEmpty()) {
        return;
    }

    /* Одна метка на всё прочитанное за пробуждение. */
    const TimeUs now = monoNowUs();
    const QString label = serialSourceLabel(port);
    const quint32 address = serialAddress(port);

    DatagramBatch batch;

    state->bytes += static_cast<quint64>(data.size());

    state->decoder.feed(reinterpret_cast<const uint8_t *>(data.constData()), static_cast<size_t>(data.size()),
                        [&](const uint8_t *message, const size_t size) {
                            Datagram d;

                            d.pcUs = now;
                            d.source = label;
                            d.srcIp = address;
                            d.srcPort = 0;
                            d.dstPort = 0;
                            d.payload = QByteArray(reinterpret_cast<const char *>(message), static_cast<int>(size));

                            batch.append(d);
                        });

    state->messages += static_cast<quint64>(batch.size());

    /* Сигнал последним: слот может закрыть порт, и state уже будет недействителен. */
    if (!batch.isEmpty()) {
        emit datagrams(batch);
    }
}

void SerialSource::failPort(const QString &port, const QString &error)
{
    Port *state = m_ports.take(port);

    if (!state) {
        return;
    }

    reportPort(port, state);

    /* Мы внутри сигнала самого устройства: удаление отложенное. */
    destroyPort(state);

    if (m_ports.isEmpty() && m_statsTimer) {
        m_statsTimer->stop();
    }

    emit portStateChanged(port, false, error);
}

void SerialSource::reportStats()
{
    /* Слот приёмника может закрывать порты, поэтому идём по копии имён. */
    const QStringList names = m_ports.keys();

    for (const QString &name : names) {
        if (Port *state = m_ports.value(name, nullptr)) {
            reportPort(name, state);
        }
    }
}

void SerialSource::reportPort(const QString &port, Port *state)
{
    const quint64 bad = state->decoder.badFrames();

    if (state->bytes == state->reportedBytes && state->messages == state->reportedMessages &&
        bad == state->reportedBad) {
        return;
    }

    state->reportedBytes = state->bytes;
    state->reportedMessages = state->messages;
    state->reportedBad = bad;

    emit portStats(port, state->bytes, state->messages, bad);
}

void SerialSource::destroyPort(Port *port)
{
    /* Больше ни одного сигнала устройства до нас не дойдёт. */
    port->device->disconnect(this);

    if (port->device->isOpen()) {
        port->device->close();
    }

    /* Зовущий мог быть внутри сигнала этого устройства: удаляем отложенно. */
    port->device->deleteLater();

    delete port;
}

} // namespace um
