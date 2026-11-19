/*
 * Захват целиком: пакеты уходят в настоящий сокет UDP, проходят поток
 * ввода-вывода и временный файл захвата, сохраняются и открываются обратно.
 */

#include "testschema.h"

#include "unimon/engine/engine.h"
#include "unimon/io/archivefolder.h"
#include "unimon/io/serialsource.h"
#include "udiag/udiag_frame.hpp"

#include <QMutex>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUdpSocket>
#include <QtTest>

#include <atomic>

using namespace um;

namespace {

constexpr TimeUs kSec = 1000000;

/* Свободный порт: занимаем сокетом на мгновение и отдаём. */
quint16 freePort()
{
    QUdpSocket probe;

    return probe.bind(QHostAddress(QHostAddress::LocalHost), quint16(0)) ? probe.localPort() : quint16(0);
}

/* "Модуль": шлёт на порт схему и данные, часы идут вровень с настоящими. */
struct Device {
    quint16 port = 0;
    QUdpSocket socket;
    QElapsedTimer clock;
    uint16_t seq = 0;
    uint16_t source = 3;

    explicit Device(const quint16 target) : port(target) { clock.start(); }

    /* Время устройства, мкс. */
    uint64_t timeUs() const { return 1000000 + static_cast<uint64_t>(clock.nsecsElapsed() / 1000); }

    void send(const testschema::Bytes &message)
    {
        socket.writeDatagram(reinterpret_cast<const char *>(message.data()), static_cast<qint64>(message.size()),
                             QHostAddress::LocalHost, port);
    }

    void sendSchema()
    {
        for (const testschema::Bytes &m : testschema::schemaMessages(source, seq, timeUs())) {
            send(m);
        }
    }

    void sendData(const uint64_t state, const int adc) { send(testschema::channelMessage(source, seq++, timeUs(), state, 1, adc)); }
};

/*
 * Вместо последовательного порта: байты в него кладёт тест. Живёт в потоке
 * ввода-вывода движка, поэтому кладут их через очередь этого потока.
 */
class FakePort : public QIODevice
{
public:
    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return m_data.size() + QIODevice::bytesAvailable(); }

    void put(const QByteArray &bytes)
    {
        m_data.append(bytes);
        emit readyRead();
    }

protected:
    qint64 readData(char *data, const qint64 max) override
    {
        const qint64 n = qMin<qint64>(max, m_data.size());

        memcpy(data, m_data.constData(), static_cast<size_t>(n));
        m_data.remove(0, static_cast<int>(n));

        return n;
    }

    qint64 writeData(const char *, qint64) override { return -1; }

private:
    QByteArray m_data;
};

/* Кадр байтового потока: так сообщение идёт по UART. */
QByteArray frame(const testschema::Bytes &message)
{
    QByteArray out;

    udiag::frame_write(message.data(), message.size(), [&](const uint8_t byte) { out.append(static_cast<char>(byte)); });

    return out;
}

void feed(FakePort *port, const QByteArray &bytes)
{
    QMetaObject::invokeMethod(port, [port, bytes] { port->put(bytes); }, Qt::BlockingQueuedConnection);
}

/* Значения и метки одного сигнала: по ним сравниваем захват до сохранения и после открытия. */
struct Snapshot {
    QVector<TimeUs> pc;
    QVector<qint64> values;

    bool operator==(const Snapshot &other) const { return pc == other.pc && values == other.values; }
};

Snapshot snapshot(const Registry &registry, const QString &path)
{
    Snapshot s;
    const int id = registry.findSignal(path);

    if (id < 0) {
        return s;
    }

    const SignalSeries &series = registry.signal(id).series;

    for (int i = 0; i < series.size(); i++) {
        s.pc.append(series.pcAt(i));
        s.values.append(series.valueAt(i));
    }

    return s;
}

} // namespace

class TestEngine : public QObject
{
    Q_OBJECT

private slots:
    void captureLifecycle()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        Engine engine;
        Registry *registry = engine.registry();
        QSignalSpy changed(&engine, &Engine::captureChanged);
        QString error;

        QVERIFY(engine.captureState() == Engine::CaptureState::Empty);
        QVERIFY(!engine.saveCapture(dir.filePath(QStringLiteral("empty.umrec")), &error));
        QVERIFY(!error.isEmpty());

        /* Первый источник начинает захват: время идёт с нуля. */
        const quint16 port = freePort();

        QVERIFY(port != 0);
        engine.startUdp(port);
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);
        QVERIFY(registry->clockRunning());
        QVERIFY(registry->now() >= 0 && registry->now() < kSec);
        QVERIFY(engine.captureStartWallMs() > 0);
        QCOMPARE(changed.count(), 1);

        Device device(port);

        device.sendSchema();
        device.sendData(1, -5);
        QTest::qWait(30);
        device.sendData(2, 40);

        const QString statePath = QStringLiteral("3A/CH/STATE");
        const QString adcPath = QStringLiteral("3A/CH/ADC");

        QTRY_COMPARE(snapshot(*registry, statePath).values, QVector<qint64>({1, 2}));

        /* Метки отсчитываются от начала захвата, а не от запуска программы. */
        QVERIFY(snapshot(*registry, statePath).pc.first() >= 0);
        QVERIFY(snapshot(*registry, statePath).pc.last() < 5 * kSec);

        /* Сохранение на ходу захват не останавливает. */
        const QString running = dir.filePath(QStringLiteral("running.umrec"));

        QVERIFY2(engine.saveCapture(running, &error), qPrintable(error));
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);
        QVERIFY(QFileInfo(running).size() > 0);

        device.sendData(0, 7);
        QTRY_COMPARE(snapshot(*registry, statePath).values.size(), 3);

        /* Последний источник выключен: захват стоит, данные остались. */
        engine.stopUdp();
        QVERIFY(engine.captureState() == Engine::CaptureState::Stopped);
        QVERIFY(!registry->clockRunning());

        const TimeUs stoppedAt = registry->now();

        QTest::qWait(60);
        QCOMPARE(registry->now(), stoppedAt);

        const Snapshot liveState = snapshot(*registry, statePath);
        const Snapshot liveAdc = snapshot(*registry, adcPath);
        const quint64 liveDatagrams = engine.ingest()->totals().datagrams;

        QCOMPARE(liveState.values, QVector<qint64>({1, 2, 0}));
        QVERIFY(liveState.pc.last() <= stoppedAt);

        const QString saved = dir.filePath(QStringLiteral("saved.umrec"));

        QVERIFY2(engine.saveCapture(saved, &error), qPrintable(error));

        /* Новый запуск стирает предыдущий захват; схему ждать не приходится. */
        engine.startUdp(port);
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);
        QCOMPARE(registry->deviceCount(), 0);
        QVERIFY(registry->now() < kSec);

        device.sendData(2, 1);
        QTRY_COMPARE(snapshot(*registry, statePath).values, QVector<qint64>({2}));
        QVERIFY(snapshot(*registry, statePath).pc.first() < 5 * kSec);

        /* Очистка на ходу: захват идёт дальше, но снова с нуля. */
        QTest::qWait(120);

        const TimeUs beforeClear = registry->now();

        engine.clearCapture();
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);
        QCOMPARE(registry->deviceCount(), 0);
        QVERIFY(registry->now() < beforeClear);

        device.sendData(1, 2);
        QTRY_COMPARE(snapshot(*registry, statePath).values, QVector<qint64>({1}));

        /* Чужой файл не открывается и ничего не меняет. */
        const QString foreign = dir.filePath(QStringLiteral("foreign.umrec"));
        QFile junk(foreign);

        QVERIFY(junk.open(QIODevice::WriteOnly));
        junk.write(QByteArray(100, 'x'));
        junk.close();
        QVERIFY(!engine.openCapture(foreign, &error));
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);
        QCOMPARE(registry->deviceCount(), 1);

        /* Открытие захвата выключает источники и показывает ровно то, что было сохранено. */
        QSignalSpy udpState(&engine, &Engine::udpStateChanged);

        QVERIFY2(engine.openCapture(saved, &error), qPrintable(error));
        QVERIFY(engine.captureState() == Engine::CaptureState::File);
        QCOMPARE(engine.captureFile(), saved);
        QVERIFY(!registry->clockRunning());
        QVERIFY(snapshot(*registry, statePath) == liveState);
        QVERIFY(snapshot(*registry, adcPath) == liveAdc);
        QCOMPARE(engine.ingest()->totals().datagrams, liveDatagrams);
        QCOMPARE(registry->now(), registry->device(0).clock.lastPc());
        QVERIFY(engine.captureStartWallMs() > 0);

        /* Пакеты, пришедшие после открытия файла, в него не подмешиваются. */
        device.sendData(2, 2);
        QTRY_VERIFY(!udpState.isEmpty());
        QTest::qWait(100);
        QVERIFY(snapshot(*registry, statePath) == liveState);

        /* Файл, сохранённый на ходу, короче: в нём только первые два значения. */
        QVERIFY2(engine.openCapture(running, &error), qPrintable(error));
        QCOMPARE(snapshot(*registry, statePath).values, QVector<qint64>({1, 2}));

        QVERIFY(engine.captureNote().isEmpty());

        /*
         * Оборванный файл показывается до обрыва, и об этом сказано. Обрыв - посреди
         * последнего блока: в нём последнее значение (сохранение на ходу закрыло
         * блок с первыми двумя).
         */
        const QString cut = dir.filePath(QStringLiteral("cut.umrec"));
        qint64 cutAt = 0;

        {
            RecordReader reader;

            QVERIFY(reader.open(saved));
            QVERIFY(reader.hasIndex());
            QVERIFY(reader.blocks().size() >= 2);
            cutAt = reader.blocks().last().offset + 20;
        }

        QVERIFY(QFile::copy(saved, cut));
        QVERIFY(QFile::resize(cut, cutAt));
        QVERIFY2(engine.openCapture(cut, &error), qPrintable(error));
        QVERIFY(!engine.captureNote().isEmpty());
        QCOMPARE(snapshot(*registry, statePath).values, QVector<qint64>({1, 2}));

        QVERIFY2(engine.openCapture(running, &error), qPrintable(error));
        QVERIFY(engine.captureNote().isEmpty());

        /* Открытый захват сохраняется под другим именем как есть. */
        const QString copy = dir.filePath(QStringLiteral("copy.umrec"));

        QVERIFY2(engine.saveCapture(copy, &error), qPrintable(error));
        QCOMPARE(QFileInfo(copy).size(), QFileInfo(running).size());

        engine.clearCapture();
        QVERIFY(engine.captureState() == Engine::CaptureState::Empty);
        QCOMPARE(registry->deviceCount(), 0);
        QVERIFY(engine.captureFile().isEmpty());

        /* После файла схемы живых устройств забыты: новый захват ждёт схему, данные придерживает. */
        engine.startUdp(port);
        device.sendData(1, 1);
        QTRY_VERIFY(engine.ingest()->totals().held >= 1);
        QCOMPARE(engine.ingest()->totals().noSchema, quint64(0));
        QCOMPARE(registry->deviceCount(), 0);
        QCOMPARE(registry->signalCount(), 0);
        device.sendSchema();
        device.sendData(2, 1);

        /* Схема пришла: придержанное разобрано, история с первого значения. */
        QTRY_COMPARE(snapshot(*registry, statePath).values, QVector<qint64>({1, 2}));
        QCOMPARE(engine.ingest()->totals().held, quint64(0));
    }

    /*
     * Сохранение на ходу - целый файл UMREC2 с оглавлением: начатый блок
     * закрывается, к копии дописывается оглавление. Открытый, он совпадает с
     * захватом на момент сохранения.
     */
    void runningSaveIsCompleteFile()
    {
        QTemporaryDir dir;
        Engine engine;
        Registry *registry = engine.registry();
        const QString statePath = QStringLiteral("3A/CH/STATE");
        const QString adcPath = QStringLiteral("3A/CH/ADC");
        const QString saved = dir.filePath(QStringLiteral("running.umrec"));
        const quint16 port = freePort();
        QString error;

        QVERIFY(port != 0);
        engine.startUdp(port);

        Device device(port);

        device.sendSchema();

        for (int i = 0; i < 5; i++) {
            device.sendData(static_cast<uint64_t>(i % 3), i * 10);
            QTest::qWait(5);
        }

        QTRY_COMPARE(snapshot(*registry, statePath).values.size(), 5);

        const Snapshot liveState = snapshot(*registry, statePath);
        const Snapshot liveAdc = snapshot(*registry, adcPath);
        const quint64 liveDatagrams = engine.ingest()->totals().datagrams;

        QVERIFY2(engine.saveCapture(saved, &error), qPrintable(error));

        RecordReader reader;

        QVERIFY(reader.open(saved));
        QCOMPARE(reader.version(), 2);
        QVERIFY(reader.hasIndex());
        QVERIFY(!reader.tailDamaged());
        QVERIFY(!reader.blocks().isEmpty());

        /* Захват идёт дальше; копия от этого не меняется. */
        const qint64 savedSize = QFileInfo(saved).size();

        device.sendData(2, 99);
        QTRY_COMPARE(snapshot(*registry, statePath).values.size(), 6);
        engine.stopUdp();
        QCOMPARE(QFileInfo(saved).size(), savedSize);

        QVERIFY2(engine.openCapture(saved, &error), qPrintable(error));
        QVERIFY2(engine.captureNote().isEmpty(), qPrintable(engine.captureNote()));
        QVERIFY(snapshot(*registry, statePath) == liveState);
        QVERIFY(snapshot(*registry, adcPath) == liveAdc);
        QCOMPARE(engine.ingest()->totals().datagrams, liveDatagrams);
    }

    /* Захват, начатый при уже известной схеме, хранит её в начале файла: без новой рассылки он разбирается. */
    void knownSchemaIsWrittenToNewCapture()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        Engine engine;
        const quint16 port = freePort();
        const QString statePath = QStringLiteral("3A/CH/STATE");
        const QString adcPath = QStringLiteral("3A/CH/ADC");
        QString error;

        QVERIFY(port != 0);
        engine.startUdp(port);

        Device device(port);

        device.sendSchema();
        device.sendData(1, -5);
        QTRY_COMPARE(snapshot(*engine.registry(), statePath).values, QVector<qint64>({1}));

        /* Новый захват на ходу: схемы устройство больше не шлёт, только данные. */
        engine.clearCapture();
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);
        QCOMPARE(engine.registry()->deviceCount(), 0);

        device.sendData(2, 40);
        QTRY_COMPARE(snapshot(*engine.registry(), statePath).values, QVector<qint64>({2}));

        const QString saved = dir.filePath(QStringLiteral("known.umrec"));

        QVERIFY2(engine.saveCapture(saved, &error), qPrintable(error));

        /* Сохранённое открывается и показывает устройство и данные с начала. */
        Engine reader;

        QVERIFY2(reader.openCapture(saved, &error), qPrintable(error));
        QVERIFY(reader.captureState() == Engine::CaptureState::File);
        QCOMPARE(reader.registry()->deviceCount(), 1);
        QCOMPARE(reader.registry()->device(0).name, testschema::deviceName(device.source));
        QCOMPARE(reader.registry()->signalCount(), testschema::kSignalCount);
        QCOMPARE(snapshot(*reader.registry(), statePath).values, QVector<qint64>({2}));
        QCOMPARE(snapshot(*reader.registry(), adcPath).values, QVector<qint64>({40}));
        QCOMPARE(reader.ingest()->totals().held, quint64(0));
        QCOMPARE(reader.ingest()->totals().noSchema, quint64(0));

        /* Схемы в файле - не принятые датаграммы: в счёт пакетов они не идут. */
        QCOMPARE(reader.ingest()->totals().datagrams, quint64(1));
    }

    /* Схемы из открытого файла к живым устройствам отношения не имеют: в новый захват они не пишутся. */
    void schemasOfOpenedFileAreNotWrittenToNewCapture()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        const QString first = dir.filePath(QStringLiteral("first.umrec"));
        const QString second = dir.filePath(QStringLiteral("second.umrec"));
        QString error;
        quint16 port = freePort();

        QVERIFY(port != 0);

        {
            Engine producer;

            producer.startUdp(port);

            Device device(port);

            device.sendSchema();
            device.sendData(1, 1);
            QTRY_COMPARE(snapshot(*producer.registry(), QStringLiteral("3A/CH/STATE")).values, QVector<qint64>({1}));
            QVERIFY2(producer.saveCapture(first, &error), qPrintable(error));
        }

        Engine engine;

        QVERIFY2(engine.openCapture(first, &error), qPrintable(error));
        QCOMPARE(engine.registry()->deviceCount(), 1);

        /* Захват начат после файла: данные есть, схемы в нём нет. */
        port = freePort();
        QVERIFY(port != 0);
        engine.startUdp(port);
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);

        Device device(port);

        device.sendData(2, 2);
        QTRY_VERIFY(engine.ingest()->totals().held >= 1);
        QCOMPARE(engine.registry()->deviceCount(), 0);
        QVERIFY2(engine.saveCapture(second, &error), qPrintable(error));

        Engine reader;

        QVERIFY2(reader.openCapture(second, &error), qPrintable(error));
        QCOMPARE(reader.registry()->deviceCount(), 0);
        QCOMPARE(reader.registry()->signalCount(), 0);
        QVERIFY(reader.ingest()->totals().held >= 1);
    }

    /*
     * Схемы живых устройств, принятые до открытия файла, тоже забыты: захват после
     * файла пишется без них - так же, как он виден на экране.
     */
    void liveSchemasBeforeOpenedFileAreNotWrittenToNewCapture()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        const QString first = dir.filePath(QStringLiteral("first.umrec"));
        const QString second = dir.filePath(QStringLiteral("second.umrec"));
        QString error;
        Engine engine;
        quint16 port = freePort();

        QVERIFY(port != 0);

        {
            engine.startUdp(port);

            Device device(port);

            device.sendSchema();
            device.sendData(1, 1);
            QTRY_COMPARE(snapshot(*engine.registry(), QStringLiteral("3A/CH/STATE")).values, QVector<qint64>({1}));
            engine.stopSources();
            QVERIFY2(engine.saveCapture(first, &error), qPrintable(error));
        }

        QVERIFY2(engine.openCapture(first, &error), qPrintable(error));

        port = freePort();
        QVERIFY(port != 0);
        engine.startUdp(port);

        Device device(port);

        device.sendData(2, 2);
        QTRY_VERIFY(engine.ingest()->totals().held >= 1);
        QCOMPARE(engine.registry()->deviceCount(), 0);
        QVERIFY2(engine.saveCapture(second, &error), qPrintable(error));

        Engine reader;

        QVERIFY2(reader.openCapture(second, &error), qPrintable(error));
        QCOMPARE(reader.registry()->deviceCount(), 0);
        QCOMPARE(reader.registry()->signalCount(), 0);
        QVERIFY(reader.ingest()->totals().held >= 1);
    }

    void marksTravelWithCapture()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        Engine engine;
        const quint16 port = freePort();
        const QString statePath = QStringLiteral("3A/CH/STATE");
        QString error;

        QVERIFY(port != 0);
        engine.startUdp(port);

        Device device(port);

        device.sendSchema();
        device.sendData(1, -5);
        QTRY_COMPARE(snapshot(*engine.registry(), statePath).values, QVector<qint64>({1}));
        engine.stopSources();
        QVERIFY(engine.captureState() == Engine::CaptureState::Stopped);

        /* Метки несохранённого захвата живут в памяти. */
        Mark point;

        point.start = 1000;
        point.signal = statePath;
        point.text = QStringLiteral("странное место");

        const int id = engine.marks()->add(point);

        engine.marks()->setNote(QStringLiteral("стенд 2"));
        QVERIFY(engine.marksFile().isEmpty());

        /* Сохранили захват - метки легли рядом и дальше ведутся в этом файле. */
        const QString saved = dir.filePath(QStringLiteral("with marks.umrec"));
        const QString marksFile = MarkStore::markFileFor(saved);

        QVERIFY2(engine.saveCapture(saved, &error), qPrintable(error));
        QVERIFY(QFileInfo::exists(marksFile));
        QCOMPARE(engine.marksFile(), marksFile);

        Mark interval;

        interval.interval = true;
        interval.start = 5000;
        interval.end = 2000;
        interval.author = MarkAuthor::Agent;
        engine.marks()->add(interval);

        /* Другой экземпляр открывает файл и видит обе метки и описание. */
        Engine reader;

        QVERIFY2(reader.openCapture(saved, &error), qPrintable(error));
        QCOMPARE(reader.marks()->marks().size(), 2);
        QCOMPARE(reader.marks()->note(), QStringLiteral("стенд 2"));
        QCOMPARE(reader.marks()->find(id)->text, QStringLiteral("странное место"));
        QCOMPARE(reader.marks()->marks()[1].start, TimeUs(2000));
        QCOMPARE(reader.marks()->marks()[1].end, TimeUs(5000));
        QVERIFY(reader.marks()->marks()[1].author == MarkAuthor::Agent);

        /* Правка в открытом захвате сразу пишется в файл. */
        reader.marks()->remove(id);

        MarkStore check;

        QVERIFY2(check.load(marksFile, &error), qPrintable(error));
        QCOMPARE(check.marks().size(), 1);

        /* Номера не переиспользуются: новая метка получает следующий номер, а не номер удалённой. */
        QCOMPARE(reader.marks()->add(point), 3);

        /* Меток и описания не осталось - файла меток нет. */
        reader.marks()->clear();
        QVERIFY(!QFileInfo::exists(marksFile));

        /* Очистка и новый захват метки стирают. */
        engine.clearCapture();
        QVERIFY(engine.marks()->isEmpty());
        QVERIFY(engine.marksFile().isEmpty());

        /* Испорченный файл меток не мешает открыть захват и не затирается. */
        const QByteArray garbage("{ not json");

        {
            QFile bad(marksFile);

            QVERIFY(bad.open(QIODevice::WriteOnly));
            bad.write(garbage);
        }

        QVERIFY2(reader.openCapture(saved, &error), qPrintable(error));
        QVERIFY(reader.marks()->isEmpty());
        QVERIFY(reader.captureNote().contains(QStringLiteral("метки не прочитаны")));
        reader.marks()->add(point);
        QCOMPARE(QFileInfo(marksFile).size(), qint64(garbage.size()));
    }

    void failedSourceDoesNotStartCapture()
    {
        Engine engine;
        QUdpSocket blocker;

        /* Порт занят без разрешения делить его: открыть не получится. */
        QVERIFY(blocker.bind(QHostAddress(QHostAddress::AnyIPv4), quint16(0), QUdpSocket::DontShareAddress));

        QSignalSpy state(&engine, &Engine::udpStateChanged);

        engine.startUdp(blocker.localPort());

        if (engine.captureState() == Engine::CaptureState::Running) {
            QSKIP("система разрешила открыть занятый порт");
        }

        QVERIFY(engine.captureState() == Engine::CaptureState::Empty);
        QTRY_COMPARE(state.count(), 1);
        QCOMPARE(state[0][0].toBool(), false);
        QVERIFY(!state[0][2].toString().isEmpty());

        /* Неудачная смена порта на ходу захват не останавливает: сокет слушает прежний порт. */
        const quint16 port = freePort();

        engine.startUdp(port);
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);
        QTRY_COMPARE(state.count(), 2);
        state.clear();

        engine.startUdp(blocker.localPort());
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);
        QTRY_COMPARE(state.count(), 1);
        QCOMPARE(state[0][0].toBool(), true);
        QCOMPARE(state[0][1].toInt(), int(port));
        QVERIFY(!state[0][2].toString().isEmpty());

        Device device(port);

        device.sendSchema();
        device.sendData(1, 1);
        QTRY_VERIFY(engine.registry()->findSignal(QStringLiteral("3A/CH/STATE")) >= 0);
    }

    /* Временный файл захвата живёт, пока жив движок, и чужой запуск его не трогает. */
    void tempFileIsRemovedWithEngine()
    {
        const auto tempFiles = [] {
            return QDir::temp().entryList({QStringLiteral("unimon-%1-*.umrec").arg(QCoreApplication::applicationPid())},
                                          QDir::Files);
        };

        const QStringList before = tempFiles();

        {
            Engine engine;
            const quint16 port = freePort();

            engine.startUdp(port);
            QTRY_COMPARE(tempFiles().size(), before.size() + 1);

            /* Второй движок при запуске чистит брошенные файлы; файл живого движка остаётся. */
            Engine other;

            QCOMPARE(tempFiles().size(), before.size() + 1);
            engine.stopUdp();
        }

        QCOMPARE(tempFiles(), before);
    }

    /*
     * Последовательный порт - такой же источник: открытие начинает захват, сообщения
     * из кадров попадают в реестр и в файл, одинаковые устройства на разных портах
     * не сливаются, порт, закрывшийся сам, останавливает захват.
     */
    void serialPortIsASource()
    {
        Engine engine;
        QHash<QString, FakePort *> ports;
        QSignalSpy states(&engine, &Engine::serialStateChanged);

        engine.serialSource()->setOpener([&](const QString &name, int, QString *error) -> QIODevice * {
            if (name == QStringLiteral("COM99")) {
                *error = QStringLiteral("нет такого порта");

                return nullptr;
            }

            auto *port = new FakePort;

            port->open(QIODevice::ReadOnly);
            ports.insert(name, port);

            return port;
        });

        /* Порт не открылся - захват не начат. */
        engine.openSerial(QStringLiteral("COM99"), 115200);
        QVERIFY(!engine.sourcesActive());
        QVERIFY(engine.captureState() == Engine::CaptureState::Empty);
        QTRY_COMPARE(states.size(), 1);
        QCOMPARE(states.first().at(1).toBool(), false);
        QVERIFY(!states.first().at(2).toString().isEmpty());

        engine.openSerial(QStringLiteral("COM3"), 115200);
        engine.openSerial(QStringLiteral("COM4"), 921600);
        QVERIFY(engine.sourcesActive());
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);

        /* На обоих портах устройство с номером источника 3; кадры приходят кусками. */
        uint16_t seq = 0;
        QByteArray stream;

        for (const testschema::Bytes &m : testschema::schemaMessages(3, seq, 1000000)) {
            stream += frame(m);
        }

        stream += frame(testschema::channelMessage(3, seq++, 1010000, 1, 1, 100));
        stream += frame(testschema::channelMessage(3, seq++, 1020000, 2, 1, 200));

        feed(ports.value(QStringLiteral("COM3")), stream.left(7));
        feed(ports.value(QStringLiteral("COM3")), stream.mid(7));
        feed(ports.value(QStringLiteral("COM4")), stream);

        QTRY_COMPARE(engine.registry()->deviceCount(), 2);
        QTRY_VERIFY(engine.registry()->findSignal(QStringLiteral("3A/CH/ADC")) >= 0);
        QTRY_VERIFY(engine.registry()->findSignal(QStringLiteral("3A #3/CH/ADC")) >= 0);
        QTRY_COMPARE(snapshot(*engine.registry(), QStringLiteral("3A/CH/ADC")).values, QVector<qint64>({100, 200}));
        QTRY_COMPARE(snapshot(*engine.registry(), QStringLiteral("3A #3/CH/ADC")).values, QVector<qint64>({100, 200}));

        /* Откуда устройство, сказано именем порта, без выдуманного адреса. */
        QStringList origins;

        for (int i = 0; i < engine.registry()->deviceCount(); i++) {
            origins.append(engine.registry()->device(i).origin);
        }

        origins.sort();
        QCOMPARE(origins, QStringList({QStringLiteral("com:COM3"), QStringLiteral("com:COM4")}));

        /* Один порт закрыли руками - захват идёт; второй закрылся сам - захват остановлен. */
        engine.closeSerial(QStringLiteral("COM3"));
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);

        FakePort *last = ports.value(QStringLiteral("COM4"));

        QMetaObject::invokeMethod(last, [last] { last->close(); }, Qt::BlockingQueuedConnection);
        QTRY_VERIFY(!engine.sourcesActive());
        QVERIFY(engine.captureState() == Engine::CaptureState::Stopped);

        /* Захват из портов сохраняется и открывается как любой другой. */
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("serial.umrec"));
        QString error;

        QVERIFY2(engine.saveCapture(path, &error), qPrintable(error));

        Engine reader;

        QVERIFY2(reader.openCapture(path, &error), qPrintable(error));
        QCOMPARE(reader.registry()->deviceCount(), 2);
        QCOMPARE(snapshot(*reader.registry(), QStringLiteral("3A/CH/ADC")).values, QVector<qint64>({100, 200}));
        QCOMPARE(snapshot(*reader.registry(), QStringLiteral("3A #3/CH/ADC")).values, QVector<qint64>({100, 200}));
    }
    /*
     * С переподключением порт, закрывшийся сам, захват не останавливает, даже
     * если он единственный: порт ждёт, а вернувшись, приносит данные того же
     * устройства на ту же ось, без ложного перезапуска. Без переподключения
     * отказ единственного порта, как и раньше, останавливает захват.
     */
    void serialReconnectKeepsCapture()
    {
        Engine engine;
        QMutex mutex;
        FakePort *current = nullptr;
        std::atomic<bool> present{true};
        std::atomic<int> opens{0};
        QSignalSpy states(&engine, &Engine::serialStateChanged);
        QSignalSpy waiting(&engine, &Engine::serialWaiting);
        const QString name = QStringLiteral("COM3");

        engine.serialSource()->setOpener([&](const QString &, int, QString *error) -> QIODevice * {
            if (!present) {
                *error = QStringLiteral("порт не найден");

                return nullptr;
            }

            auto *port = new FakePort;

            port->open(QIODevice::ReadOnly);
            opens++;

            QMutexLocker lock(&mutex);

            current = port;

            return port;
        });

        const auto port = [&]() {
            QMutexLocker lock(&mutex);

            return current;
        };

        /* Устройство не перезапускается: его часы идут вровень с настоящими и через разрыв. */
        QElapsedTimer clock;
        uint16_t seq = 0;

        clock.start();

        const auto deviceUs = [&clock]() { return 1000000 + static_cast<uint64_t>(clock.nsecsElapsed() / 1000); };

        QVERIFY(!engine.autoReconnect());
        engine.setAutoReconnect(true);
        QVERIFY(engine.autoReconnect());

        engine.openSerial(name, 115200);
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);

        QByteArray stream;

        for (const testschema::Bytes &m : testschema::schemaMessages(3, seq, deviceUs())) {
            stream += frame(m);
        }

        stream += frame(testschema::channelMessage(3, seq++, deviceUs(), 1, 1, 100));
        feed(port(), stream);
        QTRY_COMPARE(snapshot(*engine.registry(), QStringLiteral("3A/CH/ADC")).values, QVector<qint64>({100}));

        /* Переходник выдернули: порт ждёт, захват идёт. */
        present = false;

        FakePort *pulled = port();

        QMetaObject::invokeMethod(pulled, [pulled] { pulled->close(); }, Qt::BlockingQueuedConnection);
        QTRY_COMPARE(waiting.size(), 1);
        QCOMPARE(waiting.at(0).at(0).toString(), name);
        QVERIFY(engine.sourcesActive());
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);

        /* Ни одна попытка открыть порт заново не закрыла его и не остановила захват. */
        QTest::qWait(1300);
        QCOMPARE(states.size(), 1);
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);

        present = true;
        QTRY_COMPARE_WITH_TIMEOUT(states.size(), 2, 5000);
        QCOMPARE(states.at(1).at(0).toString(), name);
        QCOMPARE(states.at(1).at(1).toBool(), true);
        QCOMPARE(opens.load(), 2);

        feed(port(), frame(testschema::channelMessage(3, seq++, deviceUs(), 2, 1, 200)));
        QTRY_COMPARE(snapshot(*engine.registry(), QStringLiteral("3A/CH/ADC")).values, QVector<qint64>({100, 200}));
        QCOMPARE(engine.registry()->deviceCount(), 1);
        QCOMPARE(engine.registry()->device(0).clock.restarts(), quint32(0));
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);

        /* Без переподключения отказ единственного порта останавливает захват. */
        engine.setAutoReconnect(false);
        present = false;
        pulled = port();
        QMetaObject::invokeMethod(pulled, [pulled] { pulled->close(); }, Qt::BlockingQueuedConnection);
        QTRY_VERIFY(!engine.sourcesActive());
        QVERIFY(engine.captureState() == Engine::CaptureState::Stopped);
        QCOMPARE(waiting.size(), 1);
        QTRY_COMPARE(states.size(), 3);
        QVERIFY(!states.at(2).at(2).toString().isEmpty());
    }

    /* Стоп отменяет ожидание; порт, ждавший при выключении переподключения, закрывается и останавливает захват. */
    void stopCancelsWaitingPort()
    {
        Engine engine;
        FakePort *current = nullptr;
        std::atomic<bool> present{true};
        std::atomic<int> attempts{0};
        QMutex mutex;
        QSignalSpy states(&engine, &Engine::serialStateChanged);
        QSignalSpy waiting(&engine, &Engine::serialWaiting);

        engine.serialSource()->setOpener([&](const QString &, int, QString *error) -> QIODevice * {
            attempts++;

            if (!present) {
                *error = QStringLiteral("порт не найден");

                return nullptr;
            }

            auto *port = new FakePort;

            port->open(QIODevice::ReadOnly);

            QMutexLocker lock(&mutex);

            current = port;

            return port;
        });

        const auto pull = [&]() {
            present = false;

            FakePort *port = nullptr;

            {
                QMutexLocker lock(&mutex);

                port = current;
            }

            QMetaObject::invokeMethod(port, [port] { port->close(); }, Qt::BlockingQueuedConnection);
        };

        engine.setAutoReconnect(true);
        engine.openSerial(QStringLiteral("COM3"), 115200);
        pull();
        QTRY_COMPARE(waiting.size(), 1);

        engine.stopSources();
        QVERIFY(!engine.sourcesActive());
        QVERIFY(engine.captureState() == Engine::CaptureState::Stopped);
        QTRY_COMPARE(states.size(), 2);
        QCOMPARE(states.at(1).at(1).toBool(), false);
        QVERIFY(states.at(1).at(2).toString().isEmpty());

        const int before = attempts;

        present = true;
        QTest::qWait(1300);
        QCOMPARE(attempts.load(), before);

        /* Выключили переподключение, пока порт ждал: захват останавливается. */
        engine.openSerial(QStringLiteral("COM3"), 115200);
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);
        pull();
        QTRY_COMPARE(waiting.size(), 2);
        engine.setAutoReconnect(false);
        QTRY_VERIFY(!engine.sourcesActive());
        QVERIFY(engine.captureState() == Engine::CaptureState::Stopped);
    }

    /* Захват в папку архива: части, несохранённым не считается, "сохранить" нельзя, метки - в файлы частей. */
    void folderCaptureWritesParts()
    {
        QTemporaryDir dir;
        const QString folder = dir.filePath(QStringLiteral("arch"));
        const QString statePath = QStringLiteral("3A/CH/STATE");
        const QString adcPath = QStringLiteral("3A/CH/ADC");
        Engine engine;
        ArchiveFolderOptions options;
        QString error;

        options.folder = folder;
        options.partSeconds = 0;
        options.maxPartBytes = 3000;

        engine.configureArchive([](ArchiveFolder *archive) { archive->setPollIntervalMs(0); });
        QVERIFY2(engine.setRecordMode(Engine::RecordMode::Folder, options, &error), qPrintable(error));
        QVERIFY(engine.recordMode() == Engine::RecordMode::Folder);

        const quint16 port = freePort();

        QVERIFY(port != 0);
        engine.startUdp(port);
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);
        QVERIFY(engine.isFolderCapture());
        QVERIFY2(engine.recordError().isEmpty(), qPrintable(engine.recordError()));
        QCOMPARE(QDir(engine.captureFolder()), QDir(folder));

        /* Пока захват идёт, куда писать, не меняется. */
        QVERIFY(!engine.setRecordMode(Engine::RecordMode::TempFile, options, &error));
        QVERIFY(!error.isEmpty());

        Device device(port);

        device.sendSchema();
        device.sendData(1, 0);
        QTRY_COMPARE(snapshot(*engine.registry(), statePath).values.size(), 1);

        /* Метка в первой части. */
        Mark first;

        first.start = 1000;
        first.text = QStringLiteral("в начале");

        const int firstId = engine.marks()->add(first);

        for (int i = 1; i <= 150; i++) {
            device.sendData(static_cast<uint64_t>(i % 3), i);

            if (i % 20 == 0) {
                QTest::qWait(5);
            }
        }

        QTRY_COMPARE(snapshot(*engine.registry(), adcPath).values.size(), 151);
        QTRY_VERIFY(engine.archiveStatus().parts >= 3);
        QVERIFY(engine.archiveStatus().recording);
        QCOMPARE(QDir(engine.archiveStatus().folder), QDir(folder));

        /* Метка в текущей части - в её файл меток. */
        Mark last;

        last.start = engine.registry()->now();
        last.text = QStringLiteral("в конце");
        engine.marks()->add(last);

        const QStringList parts = archiveParts(folder);

        QVERIFY(parts.size() >= 3);
        QVERIFY(!engine.hasUnsavedCapture());
        QVERIFY(!engine.saveCapture(dir.filePath(QStringLiteral("copy.umrec")), &error));
        QVERIFY2(error.contains(QStringLiteral("уже записан в папку архива")), qPrintable(error));
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("copy.umrec"))));

        MarkStore firstMarks;
        MarkStore lastMarks;

        QVERIFY2(firstMarks.load(MarkStore::markFileFor(parts.first()), &error), qPrintable(error));
        QCOMPARE(firstMarks.marks().size(), 1);
        QCOMPARE(firstMarks.marks().first().text, QStringLiteral("в начале"));
        QCOMPARE(firstMarks.marks().first().start, TimeUs(1000));
        QVERIFY2(lastMarks.load(MarkStore::markFileFor(parts.last()), &error), qPrintable(error));
        QCOMPARE(lastMarks.marks().size(), 1);
        QCOMPARE(lastMarks.marks().first().text, QStringLiteral("в конце"));

        for (int i = 1; i + 1 < parts.size(); i++) {
            QVERIFY(!QFileInfo::exists(MarkStore::markFileFor(parts[i])));
        }

        /* Остановленный захват в папке тоже не "несохранённый"; правка метки пишется в файл её части. */
        engine.stopSources();
        QVERIFY(engine.captureState() == Engine::CaptureState::Stopped);
        QVERIFY(!engine.hasUnsavedCapture());
        QVERIFY(engine.isFolderCapture());

        Mark edited = *engine.marks()->find(firstId);

        edited.text = QStringLiteral("исправлено");
        QVERIFY(engine.marks()->update(edited));
        QVERIFY(firstMarks.load(MarkStore::markFileFor(parts.first())));
        QCOMPARE(firstMarks.marks().first().text, QStringLiteral("исправлено"));

        /* Части - один захват: все значения и обе метки. */
        Engine reader;

        QVERIFY2(reader.openCaptures(archiveParts(folder), &error), qPrintable(error));
        QCOMPARE(snapshot(*reader.registry(), adcPath).values.size(), 151);
        QCOMPARE(reader.registry()->device(0).clock.restarts(), 0);
        QCOMPARE(reader.marks()->marks().size(), 2);

        /* После открытия файла захват уже не в папке; режим записи - прежний. */
        QVERIFY2(engine.openCaptures(archiveParts(folder), &error), qPrintable(error));
        QVERIFY(!engine.isFolderCapture());
        QVERIFY(engine.recordMode() == Engine::RecordMode::Folder);
    }

    /* Кольцо удаляет старые части - вместе с ними из захвата уходят их метки. */
    void folderRingDropsMarksOfDeletedParts()
    {
        QTemporaryDir dir;
        const QString folder = dir.filePath(QStringLiteral("ring"));
        const QString statePath = QStringLiteral("3A/CH/STATE");
        Engine engine;
        ArchiveFolderOptions options;
        QString error;

        options.folder = folder;
        options.partSeconds = 0;
        options.maxPartBytes = 2000;
        options.limit = ArchiveLimit::Ring;
        options.ringMaxBytes = 6000;

        engine.configureArchive([](ArchiveFolder *archive) { archive->setPollIntervalMs(0); });
        QVERIFY(engine.setRecordMode(Engine::RecordMode::Folder, options, &error));

        const quint16 port = freePort();

        engine.startUdp(port);

        Device device(port);

        device.sendSchema();
        device.sendData(1, 0);
        QTRY_COMPARE(snapshot(*engine.registry(), statePath).values.size(), 1);

        const QString firstPart = engine.archiveStatus().file;
        Mark mark;

        mark.start = 500;
        mark.text = QStringLiteral("в первой части");

        const int id = engine.marks()->add(mark);

        QVERIFY(QFileInfo::exists(MarkStore::markFileFor(firstPart)));

        for (int i = 1; i <= 300; i++) {
            device.sendData(static_cast<uint64_t>(i % 3), i);

            if (i % 20 == 0) {
                QTest::qWait(5);
            }
        }

        QTRY_VERIFY(!QFileInfo::exists(firstPart));
        QVERIFY(!QFileInfo::exists(MarkStore::markFileFor(firstPart)));
        QTRY_VERIFY(engine.marks()->find(id) == nullptr);
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);

        /* Новая метка ложится в живую часть, а не в удалённую. */
        Mark later;

        later.start = engine.registry()->now();
        engine.marks()->add(later);
        QVERIFY(!QFileInfo::exists(MarkStore::markFileFor(firstPart)));
        QVERIFY(QFileInfo::exists(MarkStore::markFileFor(engine.archiveStatus().file)));
        engine.stopSources();
    }

    /* Временный файл тоже под сторожем места: предупреждение, затем запись останавливается, захват идёт. */
    void tempFileStopsWhenDiskIsFull()
    {
        const QString statePath = QStringLiteral("3A/CH/STATE");
        std::atomic<qint64> free(2 * kGiB);
        Engine engine;
        ArchiveFolderOptions options;
        QSignalSpy low(&engine, &Engine::spaceLow);
        QString error;

        options.minFreeBytes = kGiB;
        options.warnFreeBytes = 3 * kGiB;

        engine.configureArchive([&free](ArchiveFolder *archive) {
            archive->setPollIntervalMs(0);
            archive->setFreeSpaceQuery([&free](const QString &) { return free.load(); });
        });
        QVERIFY(engine.setRecordMode(Engine::RecordMode::TempFile, options, &error));

        const quint16 port = freePort();

        engine.startUdp(port);
        QVERIFY2(engine.recordError().isEmpty(), qPrintable(engine.recordError()));
        QVERIFY(!engine.isFolderCapture());
        QTRY_COMPARE(low.count(), 1);
        QTRY_VERIFY(engine.archiveStatus().spaceLow);
        QVERIFY(engine.archiveStatus().folder.isEmpty());

        Device device(port);

        device.sendSchema();
        device.sendData(1, 0);
        QTRY_COMPARE(snapshot(*engine.registry(), statePath).values.size(), 1);

        free = kGiB / 2;
        engine.configureArchive([](ArchiveFolder *archive) { archive->poll(); });
        QTRY_VERIFY(!engine.recordError().isEmpty());
        QVERIFY2(engine.recordError().contains(QStringLiteral("меньше минимума 1 ГБ")), qPrintable(engine.recordError()));
        QVERIFY(engine.recordError().contains(QStringLiteral("запись остановлена")));

        /* Захват на экране идёт дальше, но сохранить его нельзя: в файле не всё. */
        QVERIFY(engine.captureState() == Engine::CaptureState::Running);
        device.sendData(2, 1);
        QTRY_COMPARE(snapshot(*engine.registry(), statePath).values.size(), 2);
        QVERIFY(engine.hasUnsavedCapture());

        QTemporaryDir dir;

        QVERIFY(!engine.saveCapture(dir.filePath(QStringLiteral("x.umrec")), &error));
        QVERIFY2(error.contains(QStringLiteral("записан на диск не целиком")), qPrintable(error));
        engine.stopSources();

        /* Места меньше минимума с самого начала: захват идёт, но на диск не пишется. */
        engine.startUdp(port);
        QVERIFY2(engine.recordError().contains(QStringLiteral("запись не начата")), qPrintable(engine.recordError()));
        engine.stopSources();
    }
};

QTEST_GUILESS_MAIN(TestEngine)
#include "tst_engine.moc"
