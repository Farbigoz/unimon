#include "unimon/io/recorder.h"

#include "unimon/core/ingest.h"
#include "unimon/core/registry.h"
#include "unimon/core/timeformat.h"

#include <QDateTime>
#include <QFileInfo>
#include <QSaveFile>
#include <QSet>
#include <QtEndian>

#include <algorithm>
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

QByteArray fileHeader(const qint64 startWallMs, const TimeUs startMonoUs)
{
    QByteArray header(kMagic, sizeof(kMagic));

    put<qint64>(header, startWallMs);
    put<qint64>(header, startMonoUs);

    return header;
}

void appendRecord(QByteArray &out, const Datagram &d)
{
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

void setError(QString *error, const QString &text)
{
    if (error) {
        *error = text;
    }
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

    m_file.write(fileHeader(QDateTime::currentMSecsSinceEpoch(), startMonoUs));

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
        appendRecord(out, d);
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

bool RecordReader::readRecord(QByteArray &record)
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

    record = m_file.read(size);

    return record.size() == static_cast<int>(size);
}

bool RecordReader::next(Datagram &out)
{
    QByteArray record;

    if (!readRecord(record)) {
        return false;
    }

    const char *p = record.constData();

    out.pcUs = get<qint64>(p);
    out.srcIp = get<quint32>(p);
    out.srcPort = get<quint16>(p);
    out.dstPort = get<quint16>(p);

    const int sourceSize = get<quint16>(p);
    const int rest = record.size() - kRecordFixedSize;

    if (sourceSize > rest) {
        return false;
    }

    out.source = QString::fromUtf8(p, sourceSize);
    out.payload = QByteArray(p + sourceSize, rest - sourceSize);
    m_damaged = false;

    return true;
}

bool RecordReader::nextTime(TimeUs &pcUs)
{
    QByteArray record;

    if (!readRecord(record)) {
        return false;
    }

    const char *p = record.constData();

    pcUs = get<qint64>(p);
    p += 4 + 2 + 2; // адрес и порты

    const int sourceSize = get<quint16>(p);

    if (sourceSize > record.size() - kRecordFixedSize) {
        return false;
    }

    m_damaged = false;

    return true;
}

namespace {

QString fileName(const QString &path)
{
    return QFileInfo(path).fileName();
}

/* Один и тот же файл, как бы ни был записан путь. */
QString fileKey(const QString &path)
{
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    const QString key = canonical.isEmpty() ? info.absoluteFilePath() : canonical;

#ifdef Q_OS_WIN
    return key.toLower(); // имена файлов Windows не различают регистр
#else
    return key;
#endif
}

/*
 * Сдвиг начала next от начала prev. Один процесс - одни монотонные часы: если их
 * разница сходится с разницей по календарю, она точнее (у календаря - миллисекунды
 * и подводка часов). Разные процессы считают монотонное время каждый от своего
 * запуска, и тогда остаётся только календарь.
 */
TimeUs startDelta(const CapturePart &prev, const CapturePart &next)
{
    const TimeUs byWall = (next.startWallMs - prev.startWallMs) * 1000;
    const TimeUs byMono = next.startMonoUs - prev.startMonoUs;

    return (qAbs(byMono - byWall) <= kSameClockToleranceUs) ? byMono : byWall;
}

/* Время последней записи и число записей: просмотр файла без разбора. */
void scanPart(RecordReader &reader, CapturePart &part)
{
    TimeUs last = part.startMonoUs;
    TimeUs pc = 0;

    while (reader.nextTime(pc)) {
        last = qMax(last, pc);
        part.datagrams++;
    }

    part.durationUs = last - part.startMonoUs;
    part.damaged = reader.damaged();
}

} // namespace

bool planCaptureFiles(const QStringList &paths, QVector<CapturePart> *parts, QString *error)
{
    const bool several = paths.size() > 1;
    QVector<CapturePart> out;
    QSet<QString> seen;

    if (paths.isEmpty()) {
        setError(error, QStringLiteral("не выбрано ни одного файла"));
        return false;
    }

    for (const QString &path : paths) {
        const QString key = fileKey(path);

        if (seen.contains(key)) {
            setError(error, QStringLiteral("файл указан дважды: %1").arg(fileName(path)));
            return false;
        }

        seen.insert(key);

        RecordReader reader;
        QString text;

        if (!reader.open(path, &text)) {
            setError(error, several ? QStringLiteral("%1: %2").arg(fileName(path), text) : text);
            return false;
        }

        CapturePart part;

        part.path = path;
        part.startWallMs = reader.startWallMs();
        part.startMonoUs = reader.startMonoUs();

        /* У одного файла перекрываться не с чем: его конец узнается при чтении. */
        if (several) {
            scanPart(reader, part);
        }

        out.append(part);
    }

    std::stable_sort(out.begin(), out.end(), [](const CapturePart &a, const CapturePart &b) {
        return a.startWallMs != b.startWallMs ? a.startWallMs < b.startWallMs : a.startMonoUs < b.startMonoUs;
    });

    for (int i = 1; i < out.size(); i++) {
        const CapturePart &prev = out[i - 1];
        CapturePart &next = out[i];

        next.offsetUs = prev.offsetUs + startDelta(prev, next);

        /* Небольшое перекрытие - неточность часов на стыке, его допускаем. */
        if (next.offsetUs < prev.endUs() - kOverlapToleranceUs) {
            setError(error, QStringLiteral("файлы перекрываются по времени: %1 начат за %2 до конца %3")
                                .arg(fileName(next.path), formatDuration(prev.endUs() - next.offsetUs),
                                     fileName(prev.path)));
            return false;
        }
    }

    *parts = out;

    return true;
}

bool loadCaptureParts(const QVector<CapturePart> &parts, Registry *registry, Ingest *ingest, CaptureFileInfo *info,
                      QString *error)
{
    constexpr int kLoadBatch = 512;

    if (parts.isEmpty()) {
        setError(error, QStringLiteral("не выбрано ни одного файла"));
        return false;
    }

    RecordReader reader;

    if (!reader.open(parts.first().path, error)) {
        return false;
    }

    const TimeUs base = parts.first().startMonoUs;
    TimeUs last = base;
    QVector<CapturePart> read = parts;
    QVector<Datagram> batch;
    Datagram d;

    registry->reset();
    ingest->reset(false);
    ingest->setOrigin(base);

    batch.reserve(kLoadBatch);

    for (int i = 0; i < read.size(); i++) {
        CapturePart &part = read[i];

        part.datagrams = 0;
        part.durationUs = 0;
        part.damaged = false;

        if (i > 0 && !reader.open(part.path)) {
            part.damaged = true;
            continue;
        }

        TimeUs partLast = part.startMonoUs;

        while (reader.next(d)) {
            partLast = qMax(partLast, d.pcUs);
            d.pcUs = partTimeOnAxis(part, base, d.pcUs);
            last = qMax(last, d.pcUs);
            part.datagrams++;
            batch.append(d);

            if (batch.size() >= kLoadBatch) {
                ingest->onDatagrams(batch);
                batch.clear();
            }
        }

        part.durationUs = partLast - part.startMonoUs;
        part.damaged = reader.damaged();
    }

    ingest->onDatagrams(batch);
    registry->stopClock(last - base);
    registry->setOriginWallMs(parts.first().startWallMs);

    if (info) {
        info->startWallMs = parts.first().startWallMs;
        info->durationUs = last - base;
        info->datagrams = 0;
        info->damaged = false;

        for (const CapturePart &part : read) {
            info->datagrams += part.datagrams;
            info->damaged = info->damaged || part.damaged;
        }

        info->parts = read;
    }

    return true;
}

bool loadCaptureFiles(const QStringList &paths, Registry *registry, Ingest *ingest, CaptureFileInfo *info,
                      QString *error)
{
    QVector<CapturePart> parts;

    return planCaptureFiles(paths, &parts, error) && loadCaptureParts(parts, registry, ingest, info, error);
}

bool loadCaptureFile(const QString &path, Registry *registry, Ingest *ingest, CaptureFileInfo *info, QString *error)
{
    return loadCaptureFiles(QStringList{path}, registry, ingest, info, error);
}

QString damagedPartsNote(const QVector<CapturePart> &parts)
{
    QStringList notes;

    for (const CapturePart &part : parts) {
        if (part.damaged) {
            notes.append(QStringLiteral("файл %1 оборван или испорчен, показано то, что прочиталось: %2 датаграмм")
                             .arg(fileName(part.path))
                             .arg(part.datagrams));
        }
    }

    return notes.join(QStringLiteral("; "));
}

bool writeMergedCapture(const QVector<CapturePart> &parts, const QString &path, QString *error)
{
    constexpr int kWriteChunk = 1 << 20;

    if (parts.isEmpty()) {
        setError(error, QStringLiteral("сохранять нечего: захват пуст"));
        return false;
    }

    QSaveFile out(path);

    if (!out.open(QIODevice::WriteOnly)) {
        setError(error, out.errorString());
        return false;
    }

    const TimeUs base = parts.first().startMonoUs;
    QByteArray chunk = fileHeader(parts.first().startWallMs, base);
    Datagram d;

    for (const CapturePart &part : parts) {
        RecordReader reader;

        /* Файл, который не открылся, и при открытии захвата ничего не дал. */
        if (!reader.open(part.path)) {
            continue;
        }

        while (reader.next(d)) {
            d.pcUs = partTimeOnAxis(part, base, d.pcUs);
            appendRecord(chunk, d);

            if (chunk.size() < kWriteChunk) {
                continue;
            }

            if (out.write(chunk) != chunk.size()) {
                setError(error, out.errorString());
                out.cancelWriting();
                return false;
            }

            chunk.clear();
        }
    }

    if (out.write(chunk) != chunk.size() || !out.commit()) {
        setError(error, out.errorString());
        out.cancelWriting();
        return false;
    }

    return true;
}

} // namespace um
