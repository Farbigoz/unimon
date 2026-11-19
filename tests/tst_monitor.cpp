/*
 * Живой монитор для программы-хоста: состояние модулей, события связи и схемы,
 * архив по команде хоста и метки в нём. Поток подаётся через Monitor::feed -
 * тот же путь, что от источников, только без сокета.
 */

#include "testschema.h"

#include "unimon/engine/monitor.h"
#include "unimon/engine/player.h"
#include "unimon/io/recorder.h"
#include "unimon/io/serialsource.h"
#include "udiag/udiag_frame.hpp"

#include <QElapsedTimer>
#include <QFile>
#include <QMutex>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUdpSocket>
#include <QtTest>

#include <atomic>

using namespace um;

namespace {

/* Та же запись CH, но без поля ADC: прошивку обновили и поле убрали. */
inline constexpr uint16_t CH_SHORT_FIELDS[] = {testschema::F_STATE, testschema::F_UP};
inline constexpr udiag::record_desc_t SHORT_RECORDS[] = {udiag::make_record("CH", 4, CH_SHORT_FIELDS)};
UDIAG_SCHEMA(SHORT_SCHEMA, testschema::ENUMS, testschema::FIELDS, SHORT_RECORDS);

QByteArray toBytes(const testschema::Bytes &bytes)
{
    return QByteArray(reinterpret_cast<const char *>(bytes.data()), static_cast<int>(bytes.size()));
}

/* Модуль, который шлёт в монитор через feed; часы идут вровень с настоящими. */
struct Module {
    Monitor *monitor;
    QElapsedTimer clock;
    uint16_t seq = 0;
    uint16_t source = 3;
    uint64_t base = 1000000; // время устройства в начале, мкс

    explicit Module(Monitor *m) : monitor(m) { clock.start(); }

    uint64_t timeUs() const { return base + static_cast<uint64_t>(clock.nsecsElapsed() / 1000); }

    void send(const testschema::Bytes &message) { monitor->feed(toBytes(message), 0x0A000005, 40000, 12345); }

    void sendSchema()
    {
        for (const testschema::Bytes &m : testschema::schemaMessages(source, seq, timeUs())) {
            send(m);
        }
    }

    void sendShortSchema()
    {
        const QByteArray name = testschema::deviceName(source).toUtf8();
        const size_t parts = udiag::schema_parts(SHORT_SCHEMA, name.constData(), 64);

        for (size_t part = 0; part < parts; part++) {
            testschema::Bytes message(64);

            message.resize(udiag::build_schema_message(message.data(), 64, SHORT_SCHEMA, {source, seq++, timeUs()},
                                                       name.constData(), part));
            send(message);
        }
    }

    void sendData(const uint64_t state, const int adc)
    {
        send(testschema::channelMessage(source, seq++, timeUs(), state, 1, adc));
    }

    void sendShortData(const uint64_t state)
    {
        uint8_t buffer[udiag::UDP_MAX_MESSAGE] = {};
        udiag::data_writer w(SHORT_SCHEMA, buffer, sizeof(buffer), {source, seq++, timeUs()});

        w.begin(testschema::R_CH);
        w.set(testschema::F_STATE, state);
        w.set(testschema::F_UP, 1);
        w.end();
        send(testschema::Bytes(buffer, buffer + w.size()));
    }
};

/* Вместо последовательного порта: байты в него кладёт тест через очередь потока ввода-вывода. */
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

const QString kState = QStringLiteral("3A/CH/STATE");
const QString kAdc = QStringLiteral("3A/CH/ADC");
const QString kDevice = QStringLiteral("3A");

} // namespace

class TestMonitor : public QObject
{
    Q_OBJECT

private slots:
    void reportsSignalsAndValues()
    {
        Monitor monitor;
        QSignalSpy added(&monitor, &StateView::signalAdded);
        QSignalSpy devices(&monitor, &StateView::deviceAdded);
        QSignalSpy values(&monitor, &StateView::valuesChanged);
        Module module(&monitor);

        module.sendSchema();
        module.sendData(1, 100);

        QTRY_VERIFY(monitor.value(kAdc).valid);

        QVERIFY(monitor.hasSignal(kState));
        QCOMPARE(devices.count(), 1);
        QCOMPARE(devices.first().first().toString(), kDevice);
        QCOMPARE(added.count(), testschema::kSignalCount);
        QVERIFY(!values.isEmpty());

        const Value state = monitor.value(kState);

        QVERIFY(state.valid);
        QCOMPARE(state.kind, ValueKind::Enum);
        QCOMPARE(state.raw, qint64(1));
        QCOMPARE(state.enumName, QStringLiteral("recv"));
        QCOMPARE(state.text, QStringLiteral("recv (1)"));
        QCOMPARE(monitor.value(kAdc).number, 100.0);
        QVERIFY(state.wallMs >= monitor.originWallMs());

        /* Сигнал без данных есть, но значения у него нет. */
        QVERIFY(monitor.hasSignal(QStringLiteral("3A/ENV/TEMP")));
        QVERIFY(!monitor.value(QStringLiteral("3A/ENV/TEMP")).valid);

        QCOMPARE(monitor.device(kDevice).link, LinkState::Live);
        QVERIFY(monitor.device(kDevice).packets >= 1); // сообщения схемы - тоже приём

        /* Повтор того же значения не сообщается, новое - сообщается. */
        values.clear();
        module.sendData(1, 100);
        module.sendData(2, 100);

        QTRY_COMPARE(monitor.value(kState).raw, qint64(2));

        for (const QList<QVariant> &call : qAsConst(values)) {
            for (const Value &v : call.first().value<QVector<Value>>()) {
                QVERIFY(v.path != kAdc);
            }
        }
    }

    void unknownSignalHasNoValue()
    {
        Monitor monitor;
        const Value v = monitor.value(QStringLiteral("nope/x/y"));

        QVERIFY(!v.valid);
        QCOMPARE(v.path, QStringLiteral("nope/x/y"));
        QVERIFY(!monitor.hasDevice(QStringLiteral("nope")));
    }

    void linkGoesSilentAndBack()
    {
        Monitor monitor;
        QSignalSpy links(&monitor, &StateView::deviceLinkChanged);
        Module module(&monitor);

        monitor.setLinkTimeoutMs(300);
        module.sendSchema();
        module.sendData(1, 0);

        QTRY_COMPARE(monitor.device(kDevice).link, LinkState::Live);
        QTRY_COMPARE(monitor.device(kDevice).link, LinkState::Silent);

        module.sendData(2, 0);

        QTRY_COMPARE(monitor.device(kDevice).link, LinkState::Live);

        QCOMPARE(links.count(), 3);
        QCOMPARE(links.at(1).at(1).value<LinkState>(), LinkState::Silent);

        /* Свой таймаут устройства важнее общего. */
        monitor.setDeviceLinkTimeoutMs(kDevice, 60000);
        QTest::qWait(600);
        QCOMPARE(monitor.device(kDevice).link, LinkState::Live);
    }

    void restartIsReported()
    {
        Monitor monitor;
        QSignalSpy restarts(&monitor, &StateView::deviceRestarted);
        Module module(&monitor);

        module.base = 50000000;
        module.sendSchema();
        module.sendData(1, 0);

        QTRY_VERIFY(monitor.value(kState).valid);

        /* Время устройства пошло с нуля. */
        module.base = 0;
        module.clock.restart();
        module.sendData(2, 0);

        QTRY_COMPARE(restarts.count(), 1);
        QCOMPARE(restarts.first().first().toString(), kDevice);
        QCOMPARE(monitor.device(kDevice).restarts, quint32(1));
    }

    void fieldRemovedBySchemaChange()
    {
        Monitor monitor;
        QSignalSpy added(&monitor, &StateView::signalAdded);
        QSignalSpy removed(&monitor, &StateView::signalRemoved);
        Module module(&monitor);

        module.sendSchema();
        module.sendData(1, 100);

        QTRY_VERIFY(monitor.value(kAdc).valid);

        module.sendShortSchema();
        module.sendShortData(2);

        QTRY_COMPARE(monitor.value(kState).raw, qint64(2));
        QTRY_VERIFY(!monitor.hasSignal(kAdc));
        QVERIFY(removed.count() >= 1);
        QVERIFY(removed.contains(QVariantList{kAdc}));

        /* Поле вернули: сигнал появляется снова, с прежним значением. */
        added.clear();
        module.sendSchema();
        module.sendData(1, 300);

        QTRY_VERIFY(monitor.hasSignal(kAdc));
        QVERIFY(added.contains(QVariantList{kAdc}));
        QTRY_COMPARE(monitor.value(kAdc).number, 300.0);
    }

    void udpSource()
    {
        Monitor monitor;
        QSignalSpy states(&monitor, &Monitor::sourceStateChanged);
        QUdpSocket probe;

        QVERIFY(probe.bind(QHostAddress(QHostAddress::LocalHost), quint16(0)));

        const quint16 port = probe.localPort();

        probe.close();
        monitor.openUdp(port);

        QTRY_COMPARE(states.count(), 1);
        QCOMPARE(states.first().at(0).value<SourceKind>(), SourceKind::Udp);
        QCOMPARE(states.first().at(1).toString(), QString::number(port));
        QCOMPARE(states.first().at(2).toBool(), true);

        QUdpSocket sender;
        uint16_t seq = 0;

        for (const testschema::Bytes &m : testschema::schemaMessages(3, seq, 1000000)) {
            sender.writeDatagram(toBytes(m), QHostAddress::LocalHost, port);
        }

        sender.writeDatagram(toBytes(testschema::channelMessage(3, seq++, 1000100, 2, 1, 7)), QHostAddress::LocalHost,
                             port);

        QTRY_COMPARE(monitor.value(kState).raw, qint64(2));

        monitor.closeUdp();
        QTRY_COMPARE(states.count(), 2);
        QCOMPARE(states.last().at(2).toBool(), false);
    }

    /*
     * Переподключение: без него порт, закрывшийся сам, - это закрытие с ошибкой;
     * с ним - sourceWaiting, а когда порт вернулся, обычное открытие, и данные
     * идут дальше.
     */
    void autoReconnectSerial()
    {
        Monitor monitor;
        QMutex mutex;
        FakePort *current = nullptr;
        std::atomic<bool> present{true};
        QSignalSpy states(&monitor, &Monitor::sourceStateChanged);
        QSignalSpy waiting(&monitor, &Monitor::sourceWaiting);
        const QString name = QStringLiteral("COM5");

        monitor.serialSource()->setOpener([&](const QString &, int, QString *error) -> QIODevice * {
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

        const auto port = [&]() {
            QMutexLocker lock(&mutex);

            return current;
        };
        const auto put = [](FakePort *device, const QByteArray &bytes) {
            QMetaObject::invokeMethod(device, [device, bytes] { device->put(bytes); }, Qt::BlockingQueuedConnection);
        };
        const auto pull = [&]() {
            present = false;

            FakePort *device = port();

            QMetaObject::invokeMethod(device, [device] { device->close(); }, Qt::BlockingQueuedConnection);
        };

        /* По умолчанию выключено: отказ - закрытие с ошибкой. */
        QVERIFY(!monitor.autoReconnect());
        monitor.openSerial(name, 115200);
        QTRY_COMPARE(states.count(), 1);
        pull();
        QTRY_COMPARE(states.count(), 2);
        QCOMPARE(states.at(1).at(2).toBool(), false);
        QVERIFY(!states.at(1).at(3).toString().isEmpty());
        QVERIFY(waiting.isEmpty());

        present = true;
        monitor.setAutoReconnect(true);
        QVERIFY(monitor.autoReconnect());
        monitor.openSerial(name, 115200);
        QTRY_COMPARE(states.count(), 3);
        QCOMPARE(states.at(2).at(2).toBool(), true);

        QElapsedTimer clock;
        uint16_t seq = 0;
        QByteArray stream;

        clock.start();

        const auto deviceUs = [&clock]() { return 1000000 + static_cast<uint64_t>(clock.nsecsElapsed() / 1000); };

        for (const testschema::Bytes &m : testschema::schemaMessages(3, seq, deviceUs())) {
            stream += frame(m);
        }

        stream += frame(testschema::channelMessage(3, seq++, deviceUs(), 1, 1, 10));
        put(port(), stream);
        QTRY_COMPARE(monitor.value(kState).raw, qint64(1));

        pull();
        QTRY_COMPARE(waiting.count(), 1);
        QCOMPARE(waiting.at(0).at(0).value<SourceKind>(), SourceKind::Serial);
        QCOMPARE(waiting.at(0).at(1).toString(), name);
        QVERIFY(!waiting.at(0).at(2).toString().isEmpty());
        QCOMPARE(states.count(), 3);

        present = true;
        QTRY_COMPARE_WITH_TIMEOUT(states.count(), 4, 5000);
        QCOMPARE(states.at(3).at(1).toString(), name);
        QCOMPARE(states.at(3).at(2).toBool(), true);
        QCOMPARE(waiting.count(), 1);

        put(port(), frame(testschema::channelMessage(3, seq++, deviceUs(), 2, 1, 20)));
        QTRY_COMPARE(monitor.value(kState).raw, qint64(2));
        QCOMPARE(monitor.device(kDevice).restarts, quint32(0));

        monitor.closeSerial(name);
        QTRY_COMPARE(states.count(), 5);
        QCOMPARE(states.at(4).at(2).toBool(), false);
        QVERIFY(states.at(4).at(3).toString().isEmpty());
    }

    void interfaceLists()
    {
        Monitor monitor;
        QSignalSpy ports(&monitor, &Monitor::serialPortsChanged);
        QSignalSpy adapters(&monitor, &Monitor::adaptersChanged);

        monitor.watchInterfaces(true);

        /* Первый результат приходит всегда, даже пустой список или ошибка (нет Npcap). */
        QTRY_VERIFY(!ports.isEmpty());
        QTRY_VERIFY(!adapters.isEmpty());

        monitor.watchInterfaces(false);
    }

    void archiveIsSplitByHost()
    {
        QTemporaryDir dir;
        const QString first = dir.filePath(QStringLiteral("a.umrec"));
        const QString second = dir.filePath(QStringLiteral("b.umrec"));

        {
            Monitor monitor;
            QSignalSpy archive(&monitor, &Monitor::archiveStateChanged);
            Module module(&monitor);
            QString error;

            QVERIFY(!monitor.isArchiving());
            QVERIFY(monitor.startArchive(first, &error));
            QVERIFY(monitor.isArchiving());
            QCOMPARE(monitor.archiveFile(), first);

            module.sendSchema();
            module.sendData(1, 100);
            QTRY_VERIFY(monitor.value(kState).valid);

            QVERIFY(monitor.setArchiveNote(QStringLiteral("стенд 2")));
            QVERIFY(monitor.addMark(QStringLiteral("первый"), kState) > 0);

            /* Новый файл: схемы известны и пишутся в его начало, хотя устройство их больше не шлёт. */
            QVERIFY(monitor.startArchive(second, &error));
            QCOMPARE(monitor.archiveFile(), second);

            module.sendData(2, 200);
            QTRY_COMPARE(monitor.value(kState).raw, qint64(2));

            const qint64 now = QDateTime::currentMSecsSinceEpoch();

            QCOMPARE(monitor.addIntervalMark(now, now + 5, QStringLiteral("второй")), 1);
            QVERIFY(monitor.addMarkAt(now - 3600 * 1000, QStringLiteral("до файла"), QString(), &error) == 0);
            QVERIFY(!error.isEmpty());
            QVERIFY(monitor.archiveSize() > 0);

            monitor.stopArchive();
            QVERIFY(!monitor.isArchiving());
            QCOMPARE(monitor.addMark(QStringLiteral("некуда")), 0);

            QTRY_VERIFY(archive.count() >= 3);
        }

        Player player;
        QString error;

        QVERIFY2(player.open(first, &error), qPrintable(error));
        player.seek(player.duration());
        QCOMPARE(player.value(kState).raw, qint64(1));
        QCOMPARE(player.note(), QStringLiteral("стенд 2"));
        QCOMPARE(player.marks().size(), 1);
        QCOMPARE(player.marks().first().author, MarkAuthor::Host);
        QCOMPARE(player.marks().first().signal, kState);

        QVERIFY2(player.open(second, &error), qPrintable(error));
        QVERIFY(player.hasSignal(kState));
        player.seek(player.duration());
        QCOMPARE(player.value(kState).raw, qint64(2));
        QCOMPARE(player.value(kAdc).number, 200.0);
        QCOMPARE(player.marks().size(), 1);
        QVERIFY(player.marks().first().interval);
        QVERIFY(player.note().isEmpty());

        /*
         * Оба файла как один архив: файлы писал один процесс, поэтому b встаёт ровно
         * через разницу монотонных часов начал. Устройство на стыке не перезапускалось,
         * схемы в начале второго файла ему не мешают.
         */
        RecordReader headerA;
        RecordReader headerB;

        QVERIFY(headerA.open(first));
        QVERIFY(headerB.open(second));

        QVector<CapturePart> parts;

        QVERIFY2(planCaptureFiles({second, first}, &parts, &error), qPrintable(error));
        QCOMPARE(parts[1].path, second);
        QCOMPARE(parts[1].offsetUs, headerB.startMonoUs() - headerA.startMonoUs());

        QVERIFY2(player.open(QStringList{first, second}, &error), qPrintable(error));
        QCOMPARE(player.files(), QStringList({first, second}));
        QVERIFY2(player.fileNote().isEmpty(), qPrintable(player.fileNote()));

        const QVector<Value> history = player.history(kState, 0, player.duration());

        QCOMPARE(history.size(), 2);
        QCOMPARE(history[0].raw, qint64(1));
        QCOMPARE(history[1].raw, qint64(2));
        QVERIFY(history[1].timeUs >= parts[1].offsetUs);
        QCOMPARE(player.device(kDevice).restarts, quint32(0));
        QCOMPARE(player.device(kDevice).lostPackets, quint64(0));
        QCOMPARE(player.marks().size(), 2);
        QCOMPARE(player.note(), QStringLiteral("стенд 2"));
        QVERIFY(player.marks()[1].start >= parts[1].offsetUs);
    }

    void archiveOffAndBadPath()
    {
        Monitor monitor;
        QTemporaryDir dir;
        QString error;

        QVERIFY(monitor.startArchive(QString()));
        QVERIFY(!monitor.isArchiving());
        QCOMPARE(monitor.archiveSize(), qint64(-1));

        QVERIFY(!monitor.startArchive(dir.filePath(QStringLiteral("no/such/dir/x.umrec")), &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!monitor.isArchiving());
    }
};

QTEST_MAIN(TestMonitor)
#include "tst_monitor.moc"
