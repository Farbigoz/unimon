#include "unimon/io/archivefolder.h"

#include "unimon/core/marks.h"
#include "unimon/core/timeformat.h"
#include "unimon/io/archivewriter.h"
#include "unimon/io/partindex.h"
#include "unimon/io/recorder.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStorageInfo>
#include <QTimer>

#include <algorithm>

namespace um {

namespace {

constexpr qint64 kDayMs = 24LL * 60 * 60 * 1000;
constexpr int kMaxPartSeconds = 24 * 60 * 60;

const QString kStamp = QStringLiteral("yyyy-MM-dd_HH-mm-ss");

void setError(QString *error, const QString &text)
{
    if (error) {
        *error = text;
    }
}

QString native(const QString &path)
{
    return QDir::toNativeSeparators(path);
}

/* Имя части: приставка (пустая - любая, она же первая группа), время начала, необязательный номер повтора. */
QRegularExpression partPattern(const QString &prefix)
{
    const QString head = prefix.isEmpty() ? QStringLiteral("(.+)") : QStringLiteral("(%1)").arg(QRegularExpression::escape(prefix));

    return QRegularExpression(QStringLiteral("^%1_\\d{4}-\\d{2}-\\d{2}_\\d{2}-\\d{2}-\\d{2}(?:_\\d+)?\\.umrec$").arg(head));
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

bool validPrefix(const QString &prefix)
{
    static const QString forbidden = QStringLiteral("/\\:*?\"<>|");

    if (prefix.isEmpty() || prefix != prefix.trimmed()) {
        return false;
    }

    for (const QChar c : prefix) {
        if (forbidden.contains(c) || c.unicode() < 32) {
            return false;
        }
    }

    return true;
}

qint64 storageFree(const QString &dir)
{
    const QStorageInfo storage(dir);

    return (storage.isValid() && storage.isReady()) ? storage.bytesAvailable() : -1;
}

struct FoundPart {
    QString path;
    QString prefix;
    qint64 bytes = 0;
    qint64 startWallMs = 0;
    qint64 modifiedMs = 0;
};

/* Части в папке: имя по образцу и заголовок захвата unimon. По времени начала записи. */
QVector<FoundPart> findParts(const QString &folder, const QRegularExpression &pattern)
{
    QVector<FoundPart> out;
    const QFileInfoList files = QDir(folder).entryInfoList({QStringLiteral("*.umrec")}, QDir::Files);

    for (const QFileInfo &info : files) {
        const QRegularExpressionMatch match = pattern.match(info.fileName());

        if (!match.hasMatch()) {
            continue;
        }

        RecordHeader header;

        if (!RecordReader::readHeader(info.absoluteFilePath(), &header)) {
            continue;
        }

        FoundPart part;

        part.path = info.absoluteFilePath();
        part.prefix = match.captured(1);
        part.bytes = info.size();
        part.startWallMs = header.startWallMs;
        part.modifiedMs = info.lastModified().toMSecsSinceEpoch();
        out.append(part);
    }

    std::stable_sort(out.begin(), out.end(), [](const FoundPart &a, const FoundPart &b) {
        return a.startWallMs != b.startWallMs ? a.startWallMs < b.startWallMs : a.path < b.path;
    });

    return out;
}

} // namespace

ArchiveFolder::ArchiveFolder(ArchiveWriter *writer, QObject *parent)
    : QObject(parent),
      m_writer(writer),
      m_timer(new QTimer(this)),
      m_clock([] { return QDateTime::currentMSecsSinceEpoch(); }),
      m_freeSpace(storageFree)
{
    qRegisterMetaType<um::ArchiveStatus>("um::ArchiveStatus");

    connect(m_timer, &QTimer::timeout, this, &ArchiveFolder::poll);
    connect(m_writer, &ArchiveWriter::stateChanged, this, &ArchiveFolder::onWriterState);
}

bool ArchiveFolder::start(const ArchiveFolderOptions &options, const TimeUs nowMono, QString *error)
{
    close();

    QString problem;

    if (options.folder.trimmed().isEmpty()) {
        problem = QStringLiteral("не задана папка архива");
    } else if (!validPrefix(options.prefix)) {
        problem = QStringLiteral("недопустимая приставка имён частей: «%1»").arg(options.prefix);
    } else if (options.partSeconds < 0 || options.partSeconds > kMaxPartSeconds) {
        problem = QStringLiteral("период части должен быть от 1 с до суток (0 - не резать по времени)");
    } else if (options.maxPartBytes < 0 || options.ringMaxBytes < 0 || options.ringMaxDays < 0 || options.minFreeBytes < 0) {
        problem = QStringLiteral("пределы архива не могут быть отрицательными");
    } else if (!QDir().mkpath(options.folder)) {
        problem = QStringLiteral("не удалось создать папку архива %1").arg(native(options.folder));
    }

    if (!problem.isEmpty()) {
        setError(error, problem);
        return false;
    }

    m_options = options;
    m_folder = QDir(options.folder).absolutePath();
    m_pattern = partPattern(options.prefix);
    m_folderMode = true;
    m_warned = false;
    m_free = -1;

    scan();

    QString text;

    if (!ensureSpace(&text)) {
        setError(error, text + QStringLiteral(": запись не начата"));
        m_folderMode = false;
        emitStatus();
        return false;
    }

    if (!openPart(nowMono, error)) {
        m_folderMode = false;
        emitStatus();
        return false;
    }

    updateWarning();
    updateTimer();
    emitStatus();

    return true;
}

bool ArchiveFolder::openFile(const QString &path, const TimeUs nowMono, QString *error)
{
    close();

    m_fileDir = QFileInfo(path).absolutePath();
    m_warned = false;
    m_free = -1;

    QString text;

    if (!ensureSpace(&text)) {
        setError(error, text + QStringLiteral(": запись не начата"));
        emitStatus();
        return false;
    }

    if (!m_writer->open(path, nowMono, error)) {
        emitStatus();
        return false;
    }

    m_current = path;
    m_currentStartMs = now();

    updateWarning();
    updateTimer();
    emitStatus();

    return true;
}

void ArchiveFolder::close()
{
    const bool folder = m_folderMode;
    const QString path = m_current;

    m_folderMode = false;
    m_current.clear();
    m_boundaryMs = 0;
    m_note.clear();
    m_writer->close();

    if (folder && !path.isEmpty()) {
        emit partClosed(path);
    }

    indexClosed(path, folder);
    updateTimer();
    emitStatus();
}

void ArchiveFolder::setSpaceLimits(const qint64 minFreeBytes, const qint64 warnFreeBytes)
{
    m_fileMinFree = qMax<qint64>(0, minFreeBytes);
    m_fileWarnFree = qMax<qint64>(0, warnFreeBytes);
}

bool ArchiveFolder::setNote(const QString &note, QString *error)
{
    if (!m_writer->setNote(note, error)) {
        return false;
    }

    /* Новая часть получит то же описание: каждая часть самодостаточна. */
    if (m_folderMode) {
        m_note = note;
    }

    return true;
}

ArchiveStatus ArchiveFolder::status() const
{
    ArchiveStatus s;

    s.recording = m_writer->isRecording();
    s.folder = m_folderMode ? m_folder : QString();
    s.file = m_current;
    s.fileStartMs = m_current.isEmpty() ? 0 : m_currentStartMs;
    s.parts = m_folderMode ? m_parts.size() + (m_current.isEmpty() ? 0 : 1) : (s.recording ? 1 : 0);
    s.totalBytes = totalBytes();
    s.freeBytes = m_free;
    s.minFreeBytes = minFree();
    s.spaceLow = m_warned;

    return s;
}

QStringList ArchiveFolder::parts() const
{
    QStringList out;

    if (!m_folderMode) {
        return out;
    }

    for (const Part &part : m_parts) {
        out.append(part.path);
    }

    if (!m_current.isEmpty()) {
        out.append(m_current);
    }

    return out;
}

void ArchiveFolder::write(const QVector<um::Datagram> &batch)
{
    /*
     * Смена части - до пачки: граница периода прошла или часть уже доросла до
     * предела. Поэтому часть не остаётся пустой в конце записи, а превысить
     * предел может только на одну пачку.
     */
    if (m_folderMode && !m_current.isEmpty()) {
        const bool due = (m_boundaryMs > 0 && now() >= m_boundaryMs)
                         || (m_options.maxPartBytes > 0 && m_writer->size() >= m_options.maxPartBytes);

        if (due) {
            /*
             * Пачка могла полежать в очереди потока: её датаграммы приняты раньше,
             * чем "сейчас". Часть начинается не позже первой из них - иначе при
             * открытии одной этой части они оказались бы раньше её начала.
             */
            TimeUs start = monoNowUs();

            for (const Datagram &d : batch) {
                start = qMin(start, d.pcUs);
            }

            rotate(start);
        }
    }

    /* Без файла запись только запоминает схемы: они понадобятся следующему файлу. */
    m_writer->write(batch);
}

void ArchiveFolder::poll()
{
    if (!m_writer->isRecording()) {
        updateTimer();
        return;
    }

    /* Без данных часть тоже кончается на границе: части не расползаются по времени. */
    if (m_folderMode && m_boundaryMs > 0 && now() >= m_boundaryMs) {
        rotate(monoNowUs());
        return;
    }

    if (checkSpace()) {
        emitStatus();
    }
}

void ArchiveFolder::setClock(std::function<qint64()> clock)
{
    m_clock = std::move(clock);
}

void ArchiveFolder::setFreeSpaceQuery(std::function<qint64(const QString &)> query)
{
    m_freeSpace = std::move(query);
}

void ArchiveFolder::setPollIntervalMs(const int ms)
{
    m_pollMs = qMax(0, ms);
    updateTimer();
}

void ArchiveFolder::onWriterState(const bool recording, const QString &path, const QString &error)
{
    emit stateChanged(recording, path, error);

    /*
     * Текущий файл закрылся не здесь: запись оборвалась (диск отказал) или файл
     * закрыли в обход. Свои закрытия - close, смена части - сбрасывают текущий
     * файл до закрытия и сюда не попадают.
     */
    if (recording || m_current.isEmpty() || path != m_current) {
        return;
    }

    const bool folder = m_folderMode;

    m_current.clear();
    m_folderMode = false;
    m_boundaryMs = 0;

    if (folder) {
        emit partClosed(path);
    }

    indexClosed(path, folder);
    updateTimer();
    emitStatus();
}

void ArchiveFolder::setIndexing(const bool parts, const bool files)
{
    m_indexParts = parts;
    m_indexFiles = files;

    if ((parts || files) && !m_indexerConnected) {
        m_indexerConnected = true;
        connect(PartIndexer::instance(), &PartIndexer::indexed, this,
                [this](const QString &path, const bool ok, const QString &error) {
                    if (m_indexQueued.remove(path)) {
                        emit partIndexed(path, ok, error);
                    }
                });
    }
}

void ArchiveFolder::indexClosed(const QString &path, const bool folder)
{
    if (path.isEmpty()) {
        return;
    }

    /* Части папки продолжают друг друга по именам; одиночный файл - прежний одиночный файл. */
    if (folder) {
        m_lastFile.clear();

        if (m_indexParts) {
            m_indexQueued.insert(path);
            PartIndexer::instance()->enqueue(path);
        }

        return;
    }

    if (m_indexFiles) {
        m_indexQueued.insert(path);
        PartIndexer::instance()->enqueue(path, m_lastFile);
    }

    m_lastFile = path;
}

bool ArchiveFolder::openPart(const TimeUs nowMono, QString *error)
{
    const qint64 wall = now();
    const QString path = QDir(m_folder).filePath(freeName(wall));
    QString text;

    if (!m_writer->open(path, nowMono, &text)) {
        setError(error, QStringLiteral("часть %1 не открылась: %2").arg(native(path), text));
        return false;
    }

    m_current = path;
    m_currentStartMs = wall;
    m_boundaryMs = (m_options.partSeconds > 0) ? nextBoundary(wall) : 0;

    if (!m_note.isEmpty()) {
        m_writer->setNote(m_note);
    }

    emit partStarted(path, nowMono);

    return true;
}

void ArchiveFolder::closePart()
{
    const QString path = m_current;

    if (path.isEmpty()) {
        return;
    }

    m_current.clear();
    m_writer->close();

    emit partClosed(path);
    indexClosed(path, true);
}

void ArchiveFolder::rotate(const TimeUs nowMono)
{
    closePart();

    /* Папку могли поменять снаружи (удалили части руками): при смене части она читается заново. */
    scan();

    QString error;

    if (!ensureSpace(&error)) {
        error += QStringLiteral(": запись остановлена");
    } else if (openPart(nowMono, &error)) {
        updateWarning();
        emitStatus();
        return;
    }

    m_folderMode = false;
    m_boundaryMs = 0;
    updateTimer();

    /* Файла нет: закрытие уже сообщено, остаётся сказать, почему следующего не будет. */
    emit stateChanged(false, m_folder, error);
    emitStatus();
}

void ArchiveFolder::scan()
{
    const QString current = m_current.isEmpty() ? QString() : fileKey(m_current);

    m_parts.clear();

    for (const FoundPart &found : findParts(m_folder, m_pattern)) {
        if (!current.isEmpty() && fileKey(found.path) == current) {
            continue;
        }

        Part part;

        part.path = found.path;
        part.bytes = found.bytes;
        part.startWallMs = found.startWallMs;
        part.modifiedMs = found.modifiedMs;
        m_parts.append(part);
    }
}

QString ArchiveFolder::freeName(const qint64 wallMs) const
{
    const QDir dir(m_folder);
    const QString base = m_options.prefix + QLatin1Char('_') + QDateTime::fromMSecsSinceEpoch(wallMs).toString(kStamp);
    const QString plain = base + QStringLiteral(".umrec");

    /*
     * Номер повтора - больше всех уже занятых: кольцо удаляет старые части, и
     * номер удалённой не достаётся новой - имена остаются по порядку времени.
     */
    const QRegularExpression repeat(QStringLiteral("^%1_(\\d+)\\.umrec$").arg(QRegularExpression::escape(base)));
    int last = QFileInfo::exists(dir.filePath(plain)) ? 1 : 0;

    for (const QString &name : dir.entryList({base + QStringLiteral("_*.umrec")}, QDir::Files)) {
        const QRegularExpressionMatch match = repeat.match(name);

        if (match.hasMatch()) {
            last = qMax(last, match.captured(1).toInt());
        }
    }

    return last == 0 ? plain : QStringLiteral("%1_%2.umrec").arg(base).arg(qMax(2, last + 1));
}

qint64 ArchiveFolder::nextBoundary(const qint64 wallMs) const
{
    /* Границы - от местной полуночи через период; полночь - граница всегда. */
    const qint64 period = m_options.partSeconds;
    const QDateTime local = QDateTime::fromMSecsSinceEpoch(wallMs);
    const QDateTime midnight(local.date(), QTime(0, 0));
    const QDateTime nextMidnight(local.date().addDays(1), QTime(0, 0));
    const qint64 sinceMidnight = midnight.secsTo(local);
    const QDateTime next = midnight.addSecs((sinceMidnight / period + 1) * period);

    return qMin(next, nextMidnight).toMSecsSinceEpoch();
}

bool ArchiveFolder::ensureSpace(QString *error)
{
    QSet<QString> failed;

    if (ring()) {
        enforceRing(failed);
    }

    m_free = queryFree();

    while (ring() && m_free >= 0 && m_free < minFree() && deleteOldest(failed)) {
        m_free = queryFree();
    }

    if (m_free >= 0 && m_free < minFree()) {
        setError(error, lowSpaceText(m_free));
        return false;
    }

    return true;
}

bool ArchiveFolder::checkSpace()
{
    QString error;

    if (!ensureSpace(&error)) {
        stopWithError(error + QStringLiteral(": запись остановлена"));
        return false;
    }

    updateWarning();

    return true;
}

void ArchiveFolder::updateWarning()
{
    if (m_free < 0) {
        return;
    }

    if (m_free >= warnFree()) {
        m_warned = false;
    } else if (!m_warned) {
        m_warned = true;
        emit spaceLow(m_free);
    }
}

void ArchiveFolder::enforceRing(QSet<QString> &failed)
{
    if (m_options.ringMaxBytes > 0) {
        while (totalBytes() > m_options.ringMaxBytes && deleteOldest(failed)) {
        }
    }

    if (m_options.ringMaxDays > 0) {
        const qint64 cutoff = now() - qint64(m_options.ringMaxDays) * kDayMs;

        for (int i = 0; i < m_parts.size();) {
            const Part &part = m_parts[i];

            if (part.modifiedMs < cutoff && !failed.contains(part.path)) {
                if (deletePart(part.path)) {
                    m_parts.removeAt(i);
                    continue;
                }

                failed.insert(part.path);
            }

            i++;
        }
    }
}

bool ArchiveFolder::deleteOldest(QSet<QString> &failed)
{
    for (int i = 0; i < m_parts.size(); i++) {
        const QString path = m_parts[i].path;

        if (failed.contains(path)) {
            continue;
        }

        /* Часть удалили снаружи (папка читается заново только при смене части): её объёма уже нет. */
        if (!QFileInfo::exists(path) || deletePart(path)) {
            m_parts.removeAt(i);
            return true;
        }

        failed.insert(path);
    }

    return false;
}

bool ArchiveFolder::deletePart(const QString &path)
{
    /*
     * Удаляется только то, что точно часть этого архива: файл в его папке, имя по
     * образцу этой приставки, заголовок захвата unimon. И никогда - текущая часть.
     */
    const QFileInfo info(path);

    if (!m_folderMode || fileKey(info.absolutePath()) != fileKey(m_folder) || !m_pattern.match(info.fileName()).hasMatch()) {
        return false;
    }

    if (!m_current.isEmpty() && fileKey(path) == fileKey(m_current)) {
        return false;
    }

    RecordHeader header;

    if (!RecordReader::readHeader(path, &header)) {
        return false;
    }

    if (!QFile::remove(path)) {
        return false;
    }

    QFile::remove(MarkStore::markFileFor(path));
    QFile::remove(PartIndex::pathFor(path));

    emit partDeleted(path);

    return true;
}

void ArchiveFolder::stopWithError(const QString &error)
{
    /* Закрытие с ошибкой сообщает запись; текущий файл и режим сбрасывает onWriterState. */
    if (m_writer->isRecording()) {
        m_writer->abort(error);
        return;
    }

    m_folderMode = false;
    m_current.clear();
    updateTimer();
    emit stateChanged(false, spaceDir(), error);
    emitStatus();
}

QString ArchiveFolder::lowSpaceText(const qint64 freeBytes) const
{
    const QStorageInfo storage(spaceDir());
    const QString disk = native(storage.isValid() ? storage.rootPath() : spaceDir());
    QString text = QStringLiteral("на диске %1 свободно %2 - меньше минимума %3")
                       .arg(disk, formatSize(freeBytes), formatSize(minFree()));

    if (ring()) {
        text += QStringLiteral(", а старых частей архива для удаления не осталось");
    }

    return text;
}

qint64 ArchiveFolder::queryFree() const
{
    return m_freeSpace ? m_freeSpace(spaceDir()) : -1;
}

qint64 ArchiveFolder::minFree() const
{
    return m_folderMode ? m_options.minFreeBytes : m_fileMinFree;
}

qint64 ArchiveFolder::warnFree() const
{
    return qMax(minFree(), m_folderMode ? m_options.warnFreeBytes : m_fileWarnFree);
}

qint64 ArchiveFolder::totalBytes() const
{
    qint64 total = m_writer->isRecording() ? qMax<qint64>(0, m_writer->size()) : 0;

    if (m_folderMode) {
        for (const Part &part : m_parts) {
            total += part.bytes;
        }
    }

    return total;
}

void ArchiveFolder::updateTimer()
{
    if (m_pollMs <= 0 || !m_writer->isRecording()) {
        m_timer->stop();
    } else if (!m_timer->isActive() || m_timer->interval() != m_pollMs) {
        m_timer->start(m_pollMs);
    }
}

void ArchiveFolder::emitStatus()
{
    emit statusChanged(status());
}

QStringList archiveParts(const QString &folder, const QString &prefix)
{
    QStringList out;

    for (const FoundPart &part : findParts(folder, partPattern(prefix))) {
        out.append(part.path);
    }

    return out;
}

QStringList archivePrefixes(const QString &folder)
{
    QStringList out;

    for (const FoundPart &part : findParts(folder, partPattern(QString()))) {
        if (!out.contains(part.prefix)) {
            out.append(part.prefix);
        }
    }

    out.sort();

    return out;
}

} // namespace um
