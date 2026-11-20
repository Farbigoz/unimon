#include "unimon/engine/engine.h"

#include "unimon/io/archivefolder.h"
#include "unimon/io/archivewriter.h"
#include "unimon/io/hsrsource.h"
#include "unimon/io/serialsource.h"
#include "unimon/io/sourceset.h"
#include "unimon/io/udpsource.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>

namespace um {

namespace {

constexpr qint64 kCopyChunk = 1 << 20;

QString lockPath(const QString &tempPath)
{
    return tempPath + QStringLiteral(".lock");
}

/*
 * Временные файлы захвата, оставшиеся от аварийно закрытых запусков. Живой
 * запуск держит на своём файле замок; замок умершего процесса QLockFile
 * распознаёт сам и отдаёт.
 */
void removeStaleTempFiles()
{
    const QFileInfoList files = QDir::temp().entryInfoList(
        {QStringLiteral("unimon-*.umrec"), QStringLiteral("unimon-*.umrec.lock")}, QDir::Files);
    const QString lockSuffix = lockPath(QString());

    for (const QFileInfo &info : files) {
        /* Замок мог остаться и без файла захвата: по нему находим то же имя. */
        QString capture = info.absoluteFilePath();

        if (capture.endsWith(lockSuffix)) {
            capture.chop(lockSuffix.size());
        }

        QLockFile lock(lockPath(capture));

        lock.setStaleLockTime(0);

        if (lock.tryLock(0)) {
            QFile::remove(capture);
            lock.unlock();
        }
    }
}

QString makeTempPath()
{
    static int counter = 0;

    return QDir::temp().filePath(
        QStringLiteral("unimon-%1-%2.umrec").arg(QCoreApplication::applicationPid()).arg(counter++));
}

/*
 * Копирует первые limit байт файла (весь файл при limit < 0) и дописывает tail.
 * Своими руками: исходный файл может быть открыт на запись самой программой, и
 * системное копирование на Windows на этом спотыкается.
 */
bool copyFile(const QString &from, const QString &to, qint64 limit, const QByteArray &tail, QString &error)
{
    QFile in(from);

    if (!in.open(QIODevice::ReadOnly)) {
        error = in.errorString();

        return false;
    }

    QSaveFile out(to);

    if (!out.open(QIODevice::WriteOnly)) {
        error = out.errorString();

        return false;
    }

    if (limit < 0) {
        limit = in.size();
    }

    while (limit > 0) {
        const QByteArray chunk = in.read(qMin(limit, kCopyChunk));

        if (chunk.isEmpty() || out.write(chunk) != chunk.size()) {
            error = chunk.isEmpty() ? QStringLiteral("файл захвата короче, чем ожидалось") : out.errorString();
            out.cancelWriting();

            return false;
        }

        limit -= chunk.size();
    }

    if (out.write(tail) != tail.size() || !out.commit()) {
        error = out.errorString();

        return false;
    }

    return true;
}

} // namespace

Engine::Engine(QObject *parent)
    : QObject(parent),
      m_ingest(&m_registry),
      m_sources(new SourceSet),
      m_tempPath(makeTempPath())
{
    connect(&m_marks, &MarkStore::changed, this, &Engine::onMarksChanged);

    removeStaleTempFiles();

    m_tempLock = std::make_unique<QLockFile>(lockPath(m_tempPath));
    m_tempLock->setStaleLockTime(0);
    m_tempLock->tryLock(0);

    /* Пачка приходит сюда уже записанной во временный файл. */
    connect(m_sources.get(), &SourceSet::datagrams, this, &Engine::onLiveDatagrams);

    connect(m_sources.get(), &SourceSet::udpStateChanged, this, &Engine::udpStateChanged);
    connect(m_sources.get(), &SourceSet::adapterStateChanged, this, &Engine::adapterStateChanged);
    connect(m_sources.get(), &SourceSet::adapterStateChanged, this, &Engine::onAdapterState);
    connect(m_sources.get(), &SourceSet::serialStateChanged, this, &Engine::serialStateChanged);
    connect(m_sources.get(), &SourceSet::serialStateChanged, this, &Engine::onSerialState);
    connect(m_sources.get(), &SourceSet::adapterWaiting, this, &Engine::adapterWaiting);
    connect(m_sources.get(), &SourceSet::serialWaiting, this, &Engine::serialWaiting);
    connect(m_sources.get(), &SourceSet::serialStats, this, &Engine::serialStats);
    connect(m_sources->archive(), &ArchiveFolder::stateChanged, this, &Engine::onRecorderState);
    connect(m_sources->archive(), &ArchiveFolder::partStarted, this, &Engine::onPartStarted);
    connect(m_sources->archive(), &ArchiveFolder::partDeleted, this, &Engine::onPartDeleted);
    connect(m_sources->archive(), &ArchiveFolder::spaceLow, this, &Engine::spaceLow);
    connect(m_sources->archive(), &ArchiveFolder::statusChanged, this,
            [this](const ArchiveStatus &status) { m_archiveStatus = status; });

    /*
     * Закрытые части папки архива индексируются в фоне. Временный файл - нет: он
     * живёт до следующего захвата; сохранённый захват индексируется при открытии.
     */
    m_sources->io([this] { m_sources->archive()->setIndexing(true, false); });
}

Engine::~Engine()
{
    /* Источники и временный файл закрываются в потоке ввода-вывода; после этого файл можно стереть. */
    m_sources.reset();

    QFile::remove(m_tempPath);
    m_tempLock->unlock();
}

SerialSource *Engine::serialSource()
{
    return m_sources->serial();
}

bool Engine::setRecordMode(const RecordMode mode, const ArchiveFolderOptions &options, QString *error)
{
    if (m_state == CaptureState::Running) {
        if (error) {
            *error = QStringLiteral("идёт захват: куда его писать, меняется только между захватами");
        }

        return false;
    }

    m_recordMode = mode;
    m_recordOptions = options;

    return true;
}

void Engine::configureArchive(const std::function<void(ArchiveFolder *)> &f)
{
    m_sources->io([&] { f(m_sources->archive()); });
}

/*
 * Зовётся в потоке ввода-вывода. Начало захвата берётся здесь же: источники
 * ставят метки в этом потоке, поэтому всё прочитанное раньше получило метку
 * меньше начала, а всё прочитанное позже попадёт и в файл, и в разбор.
 *
 * Схемы, известные до начала захвата, запись сама ставит в начало файла, с
 * временем его начала: устройство может прислать схему нескоро, а без неё
 * открытый потом файл не разобрался бы. Текст в error, если файл не открылся.
 */
TimeUs Engine::startRecording(QString *error)
{
    const TimeUs origin = monoNowUs();
    ArchiveFolder *archive = m_sources->archive();

    /* Поток интерфейса ждёт в io(): настройки записи читаются без гонки. */
    if (m_recordMode == RecordMode::Folder) {
        archive->start(m_recordOptions, origin, error);
    } else {
        archive->setSpaceLimits(m_recordOptions.minFreeBytes, m_recordOptions.warnFreeBytes);
        archive->openFile(m_tempPath, origin, error);
    }

    return origin;
}

void Engine::beginCapture(const TimeUs originMono, const QString &recordError)
{
    /* Схемы из открытого файла к живым устройствам отношения не имеют. */
    const bool keepSchemas = (m_state != CaptureState::File);

    m_registry.reset();
    m_ingest.reset(keepSchemas);
    m_ingest.setOrigin(originMono);
    m_registry.startClock(originMono);

    m_origin = originMono;
    m_startWallMs = QDateTime::currentMSecsSinceEpoch();
    m_registry.setOriginWallMs(m_startWallMs);
    m_saved = false;
    m_capturePath.clear();
    m_parts.clear();
    m_archive.reset();
    m_recordError = recordError;
    m_captureNote.clear();
    m_marksPath.clear();
    m_partMarks.clear();
    m_marks.clear();
    m_acceptLive = true;
    m_state = CaptureState::Running;

    /* Папка, которая не открылась, - не захват в папку: на диске его нет вовсе. */
    m_folderCapture = (m_recordMode == RecordMode::Folder) && recordError.isEmpty();
    m_captureFolder = m_folderCapture ? QDir(m_recordOptions.folder).absolutePath() : QString();

    emit captureChanged();
}

void Engine::endCaptureIfIdle()
{
    if (m_state != CaptureState::Running || sourcesActive()) {
        return;
    }

    m_sources->io([this] { m_sources->archive()->close(); });

    /* Датаграммы, которые ещё в очереди к этому потоку, получили метку раньше: за "сейчас" они не выйдут. */
    m_registry.stopClock(monoNowUs() - m_origin);
    m_state = CaptureState::Stopped;

    emit captureChanged();
}

void Engine::startUdp(const quint16 port)
{
    const bool first = !sourcesActive();
    bool ok = false;
    TimeUs origin = 0;
    QString recordError;

    m_sources->io([&] {
        m_sources->udp()->start(port);
        ok = m_sources->udp()->isListening();

        if (ok && first) {
            origin = startRecording(&recordError);
        }
    });

    m_udpOn = ok;

    if (ok && first) {
        beginCapture(origin, recordError);
    } else {
        endCaptureIfIdle();
    }
}

void Engine::stopUdp()
{
    m_sources->io([this] { m_sources->udp()->stop(); });

    m_udpOn = false;
    endCaptureIfIdle();
}

void Engine::setHsrPort(const quint16 port)
{
    m_sources->io([this, port] { m_sources->hsr()->setPort(port); });
}

void Engine::openAdapter(const QString &id, const QString &description)
{
    const bool first = !sourcesActive();
    bool ok = false;
    TimeUs origin = 0;
    QString recordError;

    m_sources->io([&] {
        m_sources->openAdapterNow(id, description);
        ok = m_sources->hsr()->isOpen(id);

        if (ok && first) {
            origin = startRecording(&recordError);
        }
    });

    if (!ok) {
        return;
    }

    m_adapters.insert(id);

    if (first) {
        beginCapture(origin, recordError);
    }
}

void Engine::closeAdapter(const QString &id)
{
    m_sources->io([this, id] { m_sources->closeAdapterNow(id); });

    m_adapters.remove(id);
    endCaptureIfIdle();
}

void Engine::openSerial(const QString &port, const int baud)
{
    const bool first = !sourcesActive();
    bool ok = false;
    TimeUs origin = 0;
    QString recordError;

    m_sources->io([&] {
        m_sources->openSerialNow(port, baud);
        ok = m_sources->serial()->isOpen(port);

        if (ok && first) {
            origin = startRecording(&recordError);
        }
    });

    if (!ok) {
        /* Порт мог быть открыт раньше и не пережить смену скорости. */
        if (m_serials.remove(port)) {
            endCaptureIfIdle();
        }

        return;
    }

    m_serials.insert(port);

    if (first) {
        beginCapture(origin, recordError);
    }
}

void Engine::closeSerial(const QString &port)
{
    m_sources->io([this, port] { m_sources->closeSerialNow(port); });

    m_serials.remove(port);
    endCaptureIfIdle();
}

void Engine::stopSources()
{
    m_sources->io([this] { m_sources->closeAllNow(); });

    m_udpOn = false;
    m_adapters.clear();
    m_serials.clear();
    endCaptureIfIdle();
}

bool Engine::serialGone(const QString &port)
{
    bool waiting = false;

    m_sources->io([&] {
        m_sources->dropSerialNow(port, QStringLiteral("порт пропал из системы"));
        waiting = m_sources->isWaiting(SourceKind::Serial, port);
    });

    if (!waiting) {
        m_serials.remove(port);
        endCaptureIfIdle();
    }

    return waiting;
}

bool Engine::adapterGone(const QString &id)
{
    bool waiting = false;

    m_sources->io([&] {
        m_sources->dropAdapterNow(id, QStringLiteral("карта пропала из системы"));
        waiting = m_sources->isWaiting(SourceKind::Hsr, id);
    });

    if (!waiting) {
        m_adapters.remove(id);
        endCaptureIfIdle();
    }

    return waiting;
}

void Engine::setAutoReconnect(const bool on)
{
    /* Ждущие источники при выключении закроются с ошибкой; это разберут onSerialState и onAdapterState. */
    m_sources->setAutoReconnect(on);
}

bool Engine::autoReconnect() const
{
    return m_sources->autoReconnect();
}

void Engine::clearCapture()
{
    if (m_state == CaptureState::Running) {
        TimeUs origin = 0;
        QString recordError;

        m_sources->io([&] { origin = startRecording(&recordError); });
        beginCapture(origin, recordError);

        return;
    }

    m_registry.reset();
    m_ingest.reset(m_state != CaptureState::File);

    m_acceptLive = false;
    m_startWallMs = 0;
    m_capturePath.clear();
    m_parts.clear();
    m_archive.reset();
    m_recordError.clear();
    m_captureNote.clear();
    m_marksPath.clear();
    m_partMarks.clear();
    m_marks.clear();
    m_state = CaptureState::Empty;
    m_folderCapture = false;
    QFile::remove(m_tempPath);

    emit captureChanged();
}

bool Engine::openCapture(const QString &path, QString *error)
{
    return openCaptures(QStringList{path}, error);
}

bool Engine::openCaptures(const QStringList &paths, QString *error)
{
    /* Сначала проверяем, что это захват и файлы складываются: не открывшийся захват ничего не меняет. */
    QVector<CapturePart> parts;

    if (!planCaptureFiles(paths, &parts, error)) {
        return false;
    }

    stopSources();

    /* В очереди ещё могут лежать датаграммы источников: к открытому файлу они не относятся. */
    m_acceptLive = false;

    CaptureFileInfo info;

    if (!loadCaptureParts(parts, &m_registry, &m_ingest, &info, error)) {
        return false;
    }

    /*
     * Разбор прогнал файл с чистого листа и схем живых устройств больше не знает.
     * Запись забывает их тоже: следующий захват начнётся с тем, что видно на экране.
     */
    m_sources->io([this] { m_sources->writer()->forgetSchemas(); });

    const bool several = info.parts.size() > 1;

    m_startWallMs = info.startWallMs;
    m_parts = info.parts;
    m_capturePath = m_parts.first().path;
    m_recordError.clear();
    m_folderCapture = false;

    if (several) {
        m_captureNote = damagedPartsNote(m_parts);
    } else {
        m_captureNote = info.damaged ? QStringLiteral("файл оборван или испорчен, показано то, что прочиталось: %1 датаграмм")
                                           .arg(info.datagrams)
                                     : QString();
    }

    m_state = CaptureState::File;
    m_archive.reset();

    loadCaptureMarks();

    emit captureChanged();

    return true;
}

void Engine::loadCaptureMarks()
{
    const bool several = m_parts.size() > 1;

    /* Метки открытого захвата - из файла рядом с ним; дальше они туда же и пишутся. */
    m_marksPath.clear();
    m_partMarks.clear();
    m_marks.clear();
    m_marksPath = MarkStore::markFileFor(m_capturePath);

    if (several) {
        QVector<PartMarks::Part> marksParts;

        for (const CapturePart &part : qAsConst(m_parts)) {
            marksParts.append({part.path, part.offsetUs});
        }

        m_marksQuiet = true;

        const QString marksNote = m_partMarks.load(marksParts, &m_marks);

        m_marksQuiet = false;

        if (!marksNote.isEmpty()) {
            m_captureNote += (m_captureNote.isEmpty() ? QString() : QStringLiteral("; ")) + marksNote;
        }
    } else if (QFileInfo::exists(m_marksPath)) {
        QString marksError;

        m_marksQuiet = true;

        if (!m_marks.load(m_marksPath, &marksError)) {
            /* Испорченный файл меток не трогаем и поверх него не пишем. */
            m_marksPath.clear();
            m_captureNote += (m_captureNote.isEmpty() ? QString() : QStringLiteral("; "))
                             + QStringLiteral("метки не прочитаны: %1").arg(marksError);
        }

        m_marksQuiet = false;
    }
}

bool Engine::openArchive(const QStringList &paths, const ArchiveOptions &options, const IndexProgress &progress,
                         QString *error)
{
    /* Сначала индексы и весь период: не открывшийся архив ничего не меняет. */
    auto reader = std::make_shared<ArchiveReader>();

    if (!reader->open(paths, options, progress, error)) {
        return false;
    }

    return openArchive(reader, error);
}

bool Engine::openArchive(std::shared_ptr<ArchiveReader> reader, QString *error)
{
    if (!reader || !reader->isOpen()) {
        if (error) {
            *error = QStringLiteral("архив не открыт");
        }

        return false;
    }

    stopSources();
    m_acceptLive = false;

    /* Весь период без данных: устройства, интервалы приёма, сигналы и значения на конец архива. */
    m_ingest.reset(false);
    reader->fillOutline(&m_registry);
    m_sources->io([this] { m_sources->writer()->forgetSchemas(); });

    m_archive = reader;
    m_startWallMs = reader->startWallMs();
    m_parts.clear();

    for (const ArchivePart &part : reader->parts()) {
        m_parts.append(part.capture);
    }

    m_capturePath = m_parts.first().path;
    m_recordError.clear();
    m_folderCapture = false;
    m_captureNote = reader->note();
    m_state = CaptureState::File;

    loadCaptureMarks();

    emit captureChanged();

    return true;
}

QStringList Engine::captureFiles() const
{
    QStringList files;

    for (const CapturePart &part : m_parts) {
        files.append(part.path);
    }

    return files;
}

void Engine::onMarksChanged()
{
    if (m_marksQuiet || m_marksPath.isEmpty()) {
        return;
    }

    QString error;
    const bool byParts = m_folderCapture || m_partMarks.partCount() > 1;
    const bool ok = byParts ? m_partMarks.save(m_marks, &error) : writeMarks(m_marksPath, &error);

    if (!ok) {
        m_captureNote = QStringLiteral("метки не сохранены: %1").arg(error);
        emit captureChanged();
    }
}

bool Engine::writeMarks(const QString &path, QString *error)
{
    if (m_marks.isEmpty()) {
        QFile::remove(path);
        return true;
    }

    return m_marks.save(path, error);
}

bool Engine::saveCapture(const QString &path, QString *error)
{
    QString text;
    bool ok = false;

    if (m_state == CaptureState::Empty) {
        text = QStringLiteral("сохранять нечего: захват пуст");
    } else if (m_state != CaptureState::File && m_folderCapture) {
        text = QStringLiteral("захват уже записан в папку архива %1 частями; открыть их одним захватом - "
                              "«Захват → Открыть папку архива…»")
                   .arg(QDir::toNativeSeparators(m_captureFolder));
    } else if (m_state != CaptureState::File && !m_recordError.isEmpty()) {
        /* Во временном файле не то, что на экране: только начало захвата, вовсе ничего или прежний захват. */
        text = QStringLiteral("захват записан на диск не целиком (%1)").arg(m_recordError);
    } else if (m_state == CaptureState::File && m_archive) {
        text = QStringLiteral("архив открыт по участкам: он уже на диске частями, одним файлом его не сохранить");
    } else if (m_state == CaptureState::File && m_parts.size() > 1) {
        ok = saveMerged(path, text);
    } else {
        const QString source = (m_state == CaptureState::File) ? m_capturePath : m_tempPath;

        if (QFileInfo(source) == QFileInfo(path)) {
            return true;
        }

        const QString marksPath = MarkStore::markFileFor(path);

        /*
         * Идущий захват продолжает писаться, пока его копируют: в потоке записи
         * начатый блок закрывается и узнаётся, сколько записано целыми блоками, а
         * копируется это здесь, чтобы приём не стоял. К копии дописывается
         * оглавление этих блоков - получается целый файл.
         */
        qint64 limit = -1;
        QByteArray tail;

        if (m_state == CaptureState::Running) {
            RecordedPrefix prefix;

            m_sources->io([&] { prefix = m_sources->writer()->recorded(); });

            if (prefix.bytes >= 0) {
                limit = prefix.bytes;
                tail = recordTrailer(prefix.blocks, prefix.bytes);
            }
        }

        ok = copyFile(source, path, limit, tail, text);

        /* Метки едут вместе с захватом. Остановленный захват дальше ведёт их в файле рядом с сохранённым. */
        if (ok) {
            QString marksError;

            if (!writeMarks(marksPath, &marksError)) {
                ok = false;
                text = QStringLiteral("захват сохранён, но метки записать не удалось: %1").arg(marksError);
            } else if (m_state == CaptureState::Stopped) {
                m_marksPath = marksPath;
            }
        }

        if (ok && m_state == CaptureState::Stopped) {
            m_saved = true;
        }
    }

    if (!ok && error) {
        *error = text;
    }

    return ok;
}

bool Engine::saveMerged(const QString &path, QString &error)
{
    if (!writeMergedCapture(m_parts, path, &error)) {
        return false;
    }

    const QString marksPath = MarkStore::markFileFor(path);
    QString marksError;

    if (!writeMarks(marksPath, &marksError)) {
        error = QStringLiteral("захват сохранён, но метки записать не удалось: %1").arg(marksError);
        return false;
    }

    /*
     * Дальше это захват из одного сохранённого файла - такой же, каким он откроется
     * из него: та же ось, те же метки, файл цел.
     */
    CapturePart merged;

    merged.path = path;
    merged.startWallMs = m_parts.first().startWallMs;
    merged.startMonoUs = m_parts.first().startMonoUs;
    merged.durationUs = m_registry.now();

    for (const CapturePart &part : qAsConst(m_parts)) {
        merged.datagrams += part.datagrams;
    }

    m_parts = {merged};
    m_capturePath = path;
    m_marksPath = marksPath;
    m_partMarks.clear();
    m_captureNote.clear();

    emit captureChanged();

    return true;
}

bool Engine::hasUnsavedCapture() const
{
    /* Захват в папку уже на диске - если только запись не остановилась. */
    if (m_folderCapture && m_recordError.isEmpty() && m_state != CaptureState::File) {
        return false;
    }

    switch (m_state) {
    case CaptureState::Running:
        return m_ingest.totals().datagrams > 0;
    case CaptureState::Stopped:
        return !m_saved && m_ingest.totals().datagrams > 0;
    case CaptureState::Empty:
    case CaptureState::File:
        break;
    }

    return false;
}

void Engine::onLiveDatagrams(const QVector<um::Datagram> &batch)
{
    if (m_acceptLive) {
        m_ingest.onDatagrams(batch);
    }
}

void Engine::onAdapterState(const QString &id, const bool open, const QString &error)
{
    /*
     * Открытие и закрытие по команде учтены сразу в openAdapter и closeAdapter;
     * сюда они доходят с опозданием и уже ничего не значат. Интересен только
     * отказ карты во время работы: проверяем, что она действительно закрыта и
     * не ждёт переподключения. Ждущая карта сюда не приходит вовсе.
     */
    Q_UNUSED(error)

    if (open || !m_adapters.contains(id)) {
        return;
    }

    bool stillOpen = false;

    m_sources->io([&] { stillOpen = m_sources->hsr()->isOpen(id) || m_sources->isWaiting(SourceKind::Hsr, id); });

    if (!stillOpen) {
        m_adapters.remove(id);
        endCaptureIfIdle();
    }
}

void Engine::onSerialState(const QString &port, const bool open, const QString &error)
{
    /* Как у карт: интересен только порт, который закрылся сам - выдернули переходник. */
    Q_UNUSED(error)

    if (open || !m_serials.contains(port)) {
        return;
    }

    bool stillOpen = false;

    m_sources->io([&] {
        stillOpen = m_sources->serial()->isOpen(port) || m_sources->isWaiting(SourceKind::Serial, port);
    });

    if (!stillOpen) {
        m_serials.remove(port);
        endCaptureIfIdle();
    }
}

void Engine::onRecorderState(const bool, const QString &, const QString &error)
{
    if (error.isEmpty() || m_state != CaptureState::Running) {
        return;
    }

    /* Сообщение могло относиться к прежней записи, уже заменённой новой. */
    bool recording = false;

    m_sources->io([&] { recording = m_sources->writer()->isRecording(); });

    if (!recording) {
        m_recordError = error;

        emit captureChanged();
    }
}

void Engine::onPartStarted(const QString &path, const qint64 startMonoUs)
{
    /* Сообщение могло задержаться в очереди с прежнего захвата: его части начаты раньше нынешнего. */
    if (!m_folderCapture || m_state == CaptureState::File || startMonoUs < m_origin) {
        return;
    }

    m_partMarks.addPart({path, startMonoUs - m_origin});

    if (m_marksPath.isEmpty()) {
        m_marksPath = MarkStore::markFileFor(path);
    }

    /* Метки, поставленные до первой части, ложатся в файлы только теперь. */
    QString error;

    if (!m_partMarks.save(m_marks, &error)) {
        m_captureNote = QStringLiteral("метки не сохранены: %1").arg(error);
        emit captureChanged();
    }
}

void Engine::onPartDeleted(const QString &path)
{
    if (!m_folderCapture || m_state == CaptureState::File) {
        return;
    }

    /* Файл меток удалён вместе с частью: её метки уходят и из захвата. */
    const QVector<int> gone = m_partMarks.removePart(path, m_marks);

    m_marksQuiet = true;

    for (const int id : gone) {
        m_marks.remove(id);
    }

    m_marksQuiet = false;

    if (m_marksPath == MarkStore::markFileFor(path)) {
        m_marksPath = m_partMarks.partCount() > 0 ? MarkStore::markFileFor(m_partMarks.firstPart()) : QString();
    }
}

} // namespace um
