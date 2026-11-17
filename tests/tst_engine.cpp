/*
 * Захват целиком: пакеты уходят в настоящий сокет UDP, проходят поток
 * ввода-вывода и временный файл захвата, сохраняются и открываются обратно.
 */

#include "testschema.h"

#include "app/engine.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUdpSocket>
#include <QtTest>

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

        /* Оборванный файл показывается до обрыва, и об этом сказано. */
        const QString cut = dir.filePath(QStringLiteral("cut.umrec"));

        QVERIFY(QFile::copy(saved, cut));
        QVERIFY(QFile::resize(cut, QFileInfo(cut).size() - 5));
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
};

QTEST_GUILESS_MAIN(TestEngine)
#include "tst_engine.moc"
