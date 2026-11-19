#include "unimon/io/archivewriter.h"

#include "unimon/proto/udiagrx.h"

#include <QDateTime>
#include <QFile>

namespace um {

ArchiveWriter::ArchiveWriter(QObject *parent) : QObject(parent)
{
    connect(&m_recorder, &Recorder::stateChanged, this, &ArchiveWriter::onRecorderState);
}

bool ArchiveWriter::open(const QString &path, const TimeUs nowMono, QString *error)
{
    close();

    if (path.isEmpty()) {
        return true;
    }

    m_startWallMs = QDateTime::currentMSecsSinceEpoch();
    m_startMono = nowMono;
    m_lastError.clear();
    m_recorder.start(path, nowMono);

    if (!m_recorder.isRecording()) {
        if (error) {
            *error = m_lastError;
        }

        return false;
    }

    m_path = path;

    /* Схемы - в начало файла, со временем его начала: см. knownSchemaSource. */
    QVector<Datagram> known;

    for (const auto &item : m_schemas) {
        for (Datagram d : item.second.parts) {
            d.pcUs = nowMono;
            d.source = knownSchemaSource();
            known.append(d);
        }
    }

    if (!known.isEmpty()) {
        m_recorder.write(known);
    }

    if (!m_recorder.isRecording()) {
        if (error) {
            *error = m_lastError;
        }

        return false;
    }

    emit stateChanged(true, path, QString());

    return true;
}

void ArchiveWriter::close()
{
    /* stateChanged о закрытии придёт от записи; путь к тому времени уже сброшен. */
    const QString path = m_path;

    m_path.clear();
    m_marks.clear();
    m_recorder.stop();

    if (!path.isEmpty()) {
        emit stateChanged(false, path, QString());
    }
}

void ArchiveWriter::abort(const QString &error)
{
    const QString path = m_path;

    m_path.clear();
    m_marks.clear();
    m_lastError = error;
    m_recorder.stop();

    if (!path.isEmpty()) {
        emit stateChanged(false, path, error);
    }
}

int ArchiveWriter::addMark(Mark mark, QString *error)
{
    if (!isRecording()) {
        if (error) {
            *error = QStringLiteral("архив не пишется");
        }

        return 0;
    }

    mark.author = MarkAuthor::Host;

    const int id = m_marks.add(mark);

    if (!saveMarks(error)) {
        m_marks.remove(id);
        return 0;
    }

    return id;
}

bool ArchiveWriter::setNote(const QString &note, QString *error)
{
    if (!isRecording()) {
        if (error) {
            *error = QStringLiteral("архив не пишется");
        }

        return false;
    }

    m_marks.setNote(note);

    return saveMarks(error);
}

int ArchiveWriter::knownSchemaMessages() const
{
    int count = 0;

    for (const auto &item : m_schemas) {
        count += item.second.parts.size();
    }

    return count;
}

void ArchiveWriter::write(const QVector<um::Datagram> &batch)
{
    for (const Datagram &d : batch) {
        remember(d);
    }

    m_recorder.write(batch);
}

void ArchiveWriter::remember(const Datagram &d)
{
    const auto *data = reinterpret_cast<const uint8_t *>(d.payload.constData());
    const auto size = static_cast<size_t>(d.payload.size());
    udiagrx::Header h;

    if (!udiagrx::isMessage(data, size) || !udiagrx::parseHeader(data, size, h) || h.type != udiag::MSG_SCHEMA) {
        return;
    }

    const quint64 key = (quint64(d.srcIp) << 16) | h.source;
    auto it = m_schemas.find(key);

    if (it == m_schemas.end()) {
        if (m_schemas.size() >= kMaxStreams) {
            return;
        }

        it = m_schemas.emplace(key, StreamSchema()).first;
    }

    StreamSchema &schema = it->second;

    /* Новая схема устройства вытесняет прежнюю целиком. */
    if (schema.hash != h.schemaHash) {
        schema.hash = h.schemaHash;
        schema.parts.clear();
    }

    /* Номер сообщения и время в схеме меняются от рассылки к рассылке: копия части отличима только по телу. */
    const QByteArray body = d.payload.mid(udiag::HEADER_SIZE);

    for (Datagram &part : schema.parts) {
        if (part.payload.mid(udiag::HEADER_SIZE) == body) {
            part = d;
            return;
        }
    }

    if (schema.parts.size() < kMaxPartsPerStream) {
        schema.parts.append(d);
    }
}

bool ArchiveWriter::saveMarks(QString *error)
{
    const QString marksPath = MarkStore::markFileFor(m_path);

    if (m_marks.isEmpty()) {
        QFile::remove(marksPath);
        return true;
    }

    return m_marks.save(marksPath, error);
}

void ArchiveWriter::onRecorderState(const bool recording, const QString &path, const QString &error)
{
    /* Интересен только обрыв записи: начало и закрытие по команде сообщает open/close. */
    if (recording || error.isEmpty()) {
        return;
    }

    m_lastError = error;

    if (m_path.isEmpty()) {
        return; // файл не открылся: об этом скажет open()
    }

    m_path.clear();
    m_marks.clear();

    emit stateChanged(false, path, error);
}

} // namespace um
