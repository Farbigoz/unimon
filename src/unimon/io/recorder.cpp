#include "unimon/io/recorder.h"

#include "unimon/core/ingest.h"
#include "unimon/core/registry.h"

#include <QDateTime>
#include <QtEndian>

#include <cstring>

namespace um {

namespace {

constexpr char kMagic[8] = {'U', 'M', 'R', 'E', 'C', '1', '\r', '\n'};
constexpr int kFileHeaderSize = 8 + 8 + 8;
constexpr int kRecordFixedSize = 8 + 4 + 2 + 2 + 2;
constexpr quint32 kMaxRecordSize = 1u << 20;

template <class T>
void put(QByteArray &out, const T value)
{
    char raw[sizeof(T)];

    qToLittleEndian<T>(value, raw);
    out.append(raw, static_cast<int>(sizeof(T)));
}

template <class T>
T get(const char *&p)
{
    const T value = qFromLittleEndian<T>(p);

    p += sizeof(T);

    return value;
}

} // namespace

Recorder::Recorder(QObject *parent) : QObject(parent) {}

void Recorder::start(const QString &path, const TimeUs startMonoUs)
{
    stop();

    m_file.setFileName(path);

    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        emit stateChanged(false, path, m_file.errorString());
        return;
    }

    QByteArray header(kMagic, sizeof(kMagic));

    put<qint64>(header, QDateTime::currentMSecsSinceEpoch());
    put<qint64>(header, startMonoUs);
    m_file.write(header);

    emit stateChanged(true, path, QString());
}

void Recorder::stop()
{
    if (!m_file.isOpen()) {
        return;
    }

    m_file.close();

    emit stateChanged(false, m_file.fileName(), QString());
}

void Recorder::write(const QVector<um::Datagram> &batch)
{
    if (!m_file.isOpen()) {
        return;
    }

    QByteArray out;

    for (const Datagram &d : batch) {
        const QByteArray source = d.source.toUtf8().left(0xFFFF);

        put<quint32>(out, static_cast<quint32>(kRecordFixedSize + source.size() + d.payload.size()));
        put<qint64>(out, d.pcUs);
        put<quint32>(out, d.srcIp);
        put<quint16>(out, d.srcPort);
        put<quint16>(out, d.dstPort);
        put<quint16>(out, static_cast<quint16>(source.size()));
        out.append(source);
        out.append(d.payload);
    }

    /* Сбрасываем сразу: запись нужна как раз тогда, когда что-то идёт не так. */
    if (m_file.write(out) != out.size() || !m_file.flush()) {
        const QString error = m_file.errorString();
        const QString path = m_file.fileName();

        m_file.close();

        emit stateChanged(false, path, error);
    }
}

bool RecordReader::open(const QString &path, QString *error)
{
    m_file.close();
    m_file.setFileName(path);

    if (!m_file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = m_file.errorString();
        }

        return false;
    }

    const QByteArray header = m_file.read(kFileHeaderSize);

    if (header.size() != kFileHeaderSize || std::memcmp(header.constData(), kMagic, sizeof(kMagic)) != 0) {
        if (error) {
            *error = QStringLiteral("это не файл записи unimon");
        }

        m_file.close();

        return false;
    }

    const char *p = header.constData() + sizeof(kMagic);

    m_startWallMs = get<qint64>(p);
    m_startMonoUs = get<qint64>(p);
    m_damaged = false;

    return true;
}

bool RecordReader::next(Datagram &out)
{
    const QByteArray sizeRaw = m_file.read(4);

    if (sizeRaw.isEmpty()) {
        return false;
    }

    /* Дальше любой отказ - это уже не конец файла, а обрыв или порча. */
    m_damaged = true;

    if (sizeRaw.size() != 4) {
        return false;
    }

    const quint32 size = qFromLittleEndian<quint32>(sizeRaw.constData());

    if (size < static_cast<quint32>(kRecordFixedSize) || size > kMaxRecordSize) {
        return false;
    }

    const QByteArray record = m_file.read(size);

    if (record.size() != static_cast<int>(size)) {
        return false;
    }

    const char *p = record.constData();

    out.pcUs = get<qint64>(p);
    out.srcIp = get<quint32>(p);
    out.srcPort = get<quint16>(p);
    out.dstPort = get<quint16>(p);

    const int sourceSize = get<quint16>(p);
    const int rest = static_cast<int>(size) - kRecordFixedSize;

    if (sourceSize > rest) {
        return false;
    }

    out.source = QString::fromUtf8(p, sourceSize);
    out.payload = QByteArray(p + sourceSize, rest - sourceSize);
    m_damaged = false;

    return true;
}

bool loadCaptureFile(const QString &path, Registry *registry, Ingest *ingest, CaptureFileInfo *info, QString *error)
{
    constexpr int kLoadBatch = 512;
    RecordReader reader;

    if (!reader.open(path, error)) {
        return false;
    }

    const TimeUs start = reader.startMonoUs();
    TimeUs last = start;
    quint64 count = 0;
    QVector<Datagram> batch;
    Datagram d;

    registry->reset();
    ingest->reset(false);
    ingest->setOrigin(start);

    batch.reserve(kLoadBatch);

    while (reader.next(d)) {
        last = qMax(last, d.pcUs);
        count++;
        batch.append(d);

        if (batch.size() >= kLoadBatch) {
            ingest->onDatagrams(batch);
            batch.clear();
        }
    }

    ingest->onDatagrams(batch);
    registry->stopClock(last - start);
    registry->setOriginWallMs(reader.startWallMs());

    if (info) {
        info->startWallMs = reader.startWallMs();
        info->durationUs = last - start;
        info->datagrams = count;
        info->damaged = reader.damaged();
    }

    return true;
}

} // namespace um
