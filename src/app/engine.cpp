#include "app/engine.h"

#include "io/hsrsource.h"
#include "io/recorder.h"
#include "io/serialsource.h"
#include "io/udpsource.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>

namespace um {

namespace {

constexpr int kLoadBatch = 512;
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
 * Копирует первые limit байт файла (весь файл при limit < 0). Своими руками:
 * исходный файл может быть открыт на запись самой программой, и системное
 * копирование на Windows на этом спотыкается.
 */
bool copyFile(const QString &from, const QString &to, qint64 limit, QString &error)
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

    if (!out.commit()) {
        error = out.errorString();

        return false;
    }

    return true;
}

} // namespace

Engine::Engine(QObject *parent)
    : QObject(parent),
      m_ingest(&m_registry),
      m_udp(new UdpSource),
      m_hsr(new HsrSource),
      m_serial(new SerialSource),
      m_recorder(new Recorder),
      m_tempPath(makeTempPath())
{
    connect(&m_marks, &MarkStore::changed, this, &Engine::onMarksChanged);

    registerDatagramTypes();
    removeStaleTempFiles();

    m_tempLock = std::make_unique<QLockFile>(lockPath(m_tempPath));
    m_tempLock->setStaleLockTime(0);
    m_tempLock->tryLock(0);

    m_ioThread.setObjectName(QStringLiteral("unimon-io"));

    for (QObject *o : {static_cast<QObject *>(m_udp), static_cast<QObject *>(m_hsr), static_cast<QObject *>(m_serial),
                       static_cast<QObject *>(m_recorder)}) {
        o->moveToThread(&m_ioThread);
        connect(&m_ioThread, &QThread::finished, o, &QObject::deleteLater);
    }

    /* Запись стоит в потоке источников и получает датаграммы раньше разбора. */
    connect(m_udp, &UdpSource::datagrams, m_recorder, &Recorder::write);
    connect(m_hsr, &HsrSource::datagrams, m_recorder, &Recorder::write);
    connect(m_serial, &SerialSource::datagrams, m_recorder, &Recorder::write);
    connect(m_udp, &UdpSource::datagrams, this, &Engine::onLiveDatagrams);
    connect(m_hsr, &HsrSource::datagrams, this, &Engine::onLiveDatagrams);
    connect(m_serial, &SerialSource::datagrams, this, &Engine::onLiveDatagrams);

    connect(m_udp, &UdpSource::stateChanged, this, &Engine::udpStateChanged);
    connect(m_hsr, &HsrSource::adapterStateChanged, this, &Engine::adapterStateChanged);
    connect(m_hsr, &HsrSource::adapterStateChanged, this, &Engine::onAdapterState);
    connect(m_serial, &SerialSource::portStateChanged, this, &Engine::serialStateChanged);
    connect(m_serial, &SerialSource::portStateChanged, this, &Engine::onSerialState);
    connect(m_serial, &SerialSource::portStats, this, &Engine::serialStats);
    connect(m_recorder, &Recorder::stateChanged, this, &Engine::onRecorderState);

    m_ioThread.start();
}

Engine::~Engine()
{
    /* Сокеты, захват и файл закрываются в своём потоке; дожидаемся этого. */
    io([this] {
        m_udp->stop();
        m_hsr->closeAll();
        m_serial->closeAll();
        m_recorder->stop();
    });

    m_ioThread.quit();
    m_ioThread.wait();

    QFile::remove(m_tempPath);
    m_tempLock->unlock();
}

/* Выполняет f в потоке ввода-вывода и дожидается конца. */
template <class F>
void Engine::io(F &&f)
{
    QMetaObject::invokeMethod(m_recorder, std::forward<F>(f), Qt::BlockingQueuedConnection);
}

/*
 * Зовётся в потоке ввода-вывода. Начало захвата берётся здесь же: источники
 * ставят метки в этом потоке, поэтому всё прочитанное раньше получило метку
 * меньше начала, а всё прочитанное позже попадёт и в файл, и в разбор.
 *
 * known - схемы, известные до начала захвата: в файле они встают первыми, с
 * временем его начала. Устройство может прислать схему нескоро, а без неё
 * открытый потом файл не разобрался бы.
 */
TimeUs Engine::startRecording(QVector<Datagram> known)
{
    const TimeUs origin = monoNowUs();

    m_recorder->start(m_tempPath, origin);

    if (!known.isEmpty()) {
        for (Datagram &d : known) {
            d.pcUs = origin;
        }

        m_recorder->write(known);
    }

    return origin;
}

QVector<Datagram> Engine::knownSchemas() const
{
    /* Схемы из открытого файла новый захват не переживают, см. beginCapture. */
    return (m_state != CaptureState::File) ? m_ingest.knownSchemas() : QVector<Datagram>();
}

void Engine::beginCapture(const TimeUs originMono)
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
    m_recordError.clear();
    m_captureNote.clear();
    m_marksPath.clear();
    m_marks.clear();
    m_acceptLive = true;
    m_state = CaptureState::Running;

    emit captureChanged();
}

void Engine::endCaptureIfIdle()
{
    if (m_state != CaptureState::Running || sourcesActive()) {
        return;
    }

    io([this] { m_recorder->stop(); });

    /* Датаграммы, которые ещё в очереди к этому потоку, получили метку раньше: за "сейчас" они не выйдут. */
    m_registry.stopClock(monoNowUs() - m_origin);
    m_state = CaptureState::Stopped;

    emit captureChanged();
}

void Engine::startUdp(const quint16 port)
{
    const bool first = !sourcesActive();
    const QVector<Datagram> known = first ? knownSchemas() : QVector<Datagram>();
    bool ok = false;
    TimeUs origin = 0;

    io([&] {
        m_udp->start(port);
        ok = m_udp->isListening();

        if (ok && first) {
            origin = startRecording(known);
        }
    });

    m_udpOn = ok;

    if (ok && first) {
        beginCapture(origin);
    } else {
        endCaptureIfIdle();
    }
}

void Engine::stopUdp()
{
    io([this] { m_udp->stop(); });

    m_udpOn = false;
    endCaptureIfIdle();
}

void Engine::setHsrPort(const quint16 port)
{
    io([this, port] { m_hsr->setPort(port); });
}

void Engine::openAdapter(const QString &id, const QString &description)
{
    const bool first = !sourcesActive();
    const QVector<Datagram> known = first ? knownSchemas() : QVector<Datagram>();
    bool ok = false;
    TimeUs origin = 0;

    io([&] {
        m_hsr->openAdapter(id, description);
        ok = m_hsr->isOpen(id);

        if (ok && first) {
            origin = startRecording(known);
        }
    });

    if (!ok) {
        return;
    }

    m_adapters.insert(id);

    if (first) {
        beginCapture(origin);
    }
}

void Engine::closeAdapter(const QString &id)
{
    io([this, id] { m_hsr->closeAdapter(id); });

    m_adapters.remove(id);
    endCaptureIfIdle();
}

void Engine::openSerial(const QString &port, const int baud)
{
    const bool first = !sourcesActive();
    const QVector<Datagram> known = first ? knownSchemas() : QVector<Datagram>();
    bool ok = false;
    TimeUs origin = 0;

    io([&] {
        m_serial->openPort(port, baud);
        ok = m_serial->isOpen(port);

        if (ok && first) {
            origin = startRecording(known);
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
        beginCapture(origin);
    }
}

void Engine::closeSerial(const QString &port)
{
    io([this, port] { m_serial->closePort(port); });

    m_serials.remove(port);
    endCaptureIfIdle();
}

void Engine::stopSources()
{
    io([this] {
        m_udp->stop();
        m_hsr->closeAll();
        m_serial->closeAll();
    });

    m_udpOn = false;
    m_adapters.clear();
    m_serials.clear();
    endCaptureIfIdle();
}

void Engine::clearCapture()
{
    if (m_state == CaptureState::Running) {
        const QVector<Datagram> known = knownSchemas();
        TimeUs origin = 0;

        io([&] { origin = startRecording(known); });
        beginCapture(origin);

        return;
    }

    m_registry.reset();
    m_ingest.reset(m_state != CaptureState::File);

    m_acceptLive = false;
    m_startWallMs = 0;
    m_capturePath.clear();
    m_recordError.clear();
    m_captureNote.clear();
    m_marksPath.clear();
    m_marks.clear();
    m_state = CaptureState::Empty;
    QFile::remove(m_tempPath);

    emit captureChanged();
}

bool Engine::openCapture(const QString &path, QString *error)
{
    RecordReader reader;

    if (!reader.open(path, error)) {
        return false;
    }

    stopSources();

    /* В очереди ещё могут лежать датаграммы источников: к открытому файлу они не относятся. */
    m_acceptLive = false;

    const TimeUs start = reader.startMonoUs();
    TimeUs last = start;
    quint64 count = 0;
    QVector<Datagram> batch;
    Datagram d;

    m_registry.reset();
    m_ingest.reset(false);
    m_ingest.setOrigin(start);

    batch.reserve(kLoadBatch);

    while (reader.next(d)) {
        last = qMax(last, d.pcUs);
        count++;
        batch.append(d);

        if (batch.size() >= kLoadBatch) {
            m_ingest.onDatagrams(batch);
            batch.clear();
        }
    }

    m_ingest.onDatagrams(batch);
    m_registry.stopClock(last - start);

    m_startWallMs = reader.startWallMs();
    m_registry.setOriginWallMs(m_startWallMs);
    m_capturePath = path;
    m_recordError.clear();
    m_captureNote = reader.damaged()
                        ? QStringLiteral("файл оборван или испорчен, показано то, что прочиталось: %1 датаграмм").arg(count)
                        : QString();
    m_state = CaptureState::File;

    /* Метки открытого захвата - из файла рядом с ним; дальше они туда же и пишутся. */
    m_marksPath.clear();
    m_marks.clear();
    m_marksPath = MarkStore::markFileFor(path);

    if (QFileInfo::exists(m_marksPath)) {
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

    emit captureChanged();

    return true;
}

void Engine::onMarksChanged()
{
    if (m_marksQuiet || m_marksPath.isEmpty()) {
        return;
    }

    QString error;

    if (!writeMarks(m_marksPath, &error)) {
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
    } else if (m_state != CaptureState::File && !m_recordError.isEmpty()) {
        /* Во временном файле не то, что на экране: только начало захвата или вовсе прежний захват. */
        text = QStringLiteral("захват не записывался на диск (%1)").arg(m_recordError);
    } else {
        const QString source = (m_state == CaptureState::File) ? m_capturePath : m_tempPath;

        if (QFileInfo(source) == QFileInfo(path)) {
            return true;
        }

        const QString marksPath = MarkStore::markFileFor(path);

        /*
         * Идущий захват продолжает писаться, пока его копируют: в потоке записи
         * узнаём только, сколько уже записано целыми записями, а копируем здесь,
         * чтобы приём не стоял.
         */
        qint64 limit = -1;

        if (m_state == CaptureState::Running) {
            io([&] { limit = m_recorder->position(); });
        }

        ok = copyFile(source, path, limit, text);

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

bool Engine::hasUnsavedCapture() const
{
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
     * отказ карты во время работы: проверяем, что она действительно закрыта.
     */
    Q_UNUSED(error)

    if (open || !m_adapters.contains(id)) {
        return;
    }

    bool stillOpen = false;

    io([&] { stillOpen = m_hsr->isOpen(id); });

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

    io([&] { stillOpen = m_serial->isOpen(port); });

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

    io([&] { recording = m_recorder->isRecording(); });

    if (!recording) {
        m_recordError = error;

        emit captureChanged();
    }
}

} // namespace um
