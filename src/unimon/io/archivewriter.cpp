#include "unimon/io/archivewriter.h"

#include "unimon/proto/udiagrx.h"

#include <QFile>

namespace um {

ArchiveWriter::ArchiveWriter(QObject *parent) : QObject(parent), m_recorder(this)
{
    /* Запись - дочерний объект: вместе с этим уходит в поток ввода-вывода, и её таймер блоков работает там. */
    connect(&m_recorder, &Recorder::stateChanged, this, &ArchiveWriter::onRecorderState);
}

bool ArchiveWriter::open(const QString &path, const TimeUs nowMono, QString *error)
{
    close();

    if (path.isEmpty()) {
        return true;
    }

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
    m_startWallMs = m_recorder.startWallMs();
    m_fresh = true;

    /* Схемы - в начало файла, со временем его начала (см. knownSchemaSource); ложатся с первой пачкой. */
    m_known.clear();

    for (const auto &item : m_schemas) {
        for (Datagram d : item.second.parts) {
            d.source = knownSchemaSource();
            m_known.append(d);
        }
    }

    emit stateChanged(true, path, QString());

    return true;
}

void ArchiveWriter::close()
{
    /* stateChanged о закрытии придёт от записи; путь к тому времени уже сброшен. */
    const QString path = m_path;

    /* Файл без единой пачки - всё равно со схемами, как будто они пришли. */
    writeKnown();

    m_path.clear();
    m_marks.clear();
    m_known.clear();
    m_fresh = false;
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
    m_known.clear();
    m_fresh = false;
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

RecordedPrefix ArchiveWriter::recorded()
{
    /* Копия - целый захват: со схемами, даже если пачек ещё не было. */
    writeKnown();
    m_recorder.closeBlock();

    return m_recorder.recorded();
}

void ArchiveWriter::write(const QVector<um::Datagram> &batch)
{
    if (m_fresh && m_recorder.isRecording() && !batch.isEmpty()) {
        TimeUs first = batch.first().pcUs;

        for (const Datagram &d : batch) {
            first = qMin(first, d.pcUs);
        }

        if (first < m_startMono) {
            moveStartTo(first);
        }

        writeKnown();
    }

    for (const Datagram &d : batch) {
        remember(d);
    }

    m_recorder.write(batch);
}

void ArchiveWriter::writeKnown()
{
    if (!m_fresh || !m_recorder.isRecording()) {
        return;
    }

    m_fresh = false;

    for (Datagram &d : m_known) {
        d.pcUs = m_startMono;
    }

    if (!m_known.isEmpty()) {
        m_recorder.write(m_known);
    }

    m_known.clear();
}

void ArchiveWriter::moveStartTo(const TimeUs startMono)
{
    const TimeUs shift = m_startMono - startMono;
    const qint64 wallMs = m_startWallMs - (shift + 999) / 1000;

    if (!m_recorder.setStart(wallMs, startMono)) {
        return; // запись оборвалась: об этом скажет onRecorderState
    }

    m_startMono = startMono;
    m_startWallMs = wallMs;

    /* Время меток - от начала файла: метки остаются на своих местах. */
    if (m_marks.marks().isEmpty()) {
        return;
    }

    const QVector<Mark> marks = m_marks.marks();

    for (Mark mark : marks) {
        mark.start += shift;
        mark.end += shift;
        m_marks.update(mark);
    }

    saveMarks(nullptr);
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
    m_known.clear();
    m_fresh = false;

    emit stateChanged(false, path, error);
}

} // namespace um
