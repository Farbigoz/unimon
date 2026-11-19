/*
 * Набор источников: поток ввода-вывода, порядок "сначала запись, потом разбор",
 * feed, сигналы состояния, переподключение пропавших портов и закрытие с
 * открытыми источниками.
 */

#include "unimon/io/archivewriter.h"
#include "unimon/io/hsrsource.h"
#include "unimon/io/serialsource.h"
#include "unimon/io/sourceset.h"
#include "unimon/io/udpsource.h"

#include "udiag/udiag_frame.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QMutex>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUdpSocket>
#include <QtTest>

#include <atomic>
#include <cstring>

using namespace um;

namespace {

quint16 freePort()
{
    QUdpSocket probe;

    return probe.bind(QHostAddress(QHostAddress::LocalHost), quint16(0)) ? probe.localPort() : quint16(0);
}

/* Последовательный порт без порта: тест кладёт байты и получает readyRead. */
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
QByteArray frame(const QByteArray &message)
{
    QByteArray out;

    udiag::frame_write(reinterpret_cast<const uint8_t *>(message.constData()), static_cast<size_t>(message.size()),
                       [&out](const uint8_t b) { out.append(static_cast<char>(b)); });

    return out;
}

/* Что уже лежит в файле записи. */
QVector<Datagram> readBack(const QString &path)
{
    QVector<Datagram> out;
    RecordReader reader;
    Datagram d;

    if (!reader.open(path)) {
        return out;
    }

    while (reader.next(d)) {
        out.append(d);
    }

    return out;
}

/*
 * Порты, которые можно выдернуть и вставить обратно. Открыватель зовётся в
 * потоке ввода-вывода, поэтому общее с тестом - под замком.
 */
struct Plugs {
    QMutex mutex;
    QSet<QString> missing;
    QHash<QString, FakePort *> ports; // последнее открытое устройство порта
    QVector<QPair<QString, int>> opened; // удачные открытия: порт и скорость
    std::atomic<int> attempts{0};       // все попытки, в том числе неудачные

    SerialSource::Opener opener()
    {
        return [this](const QString &name, const int baud, QString *error) -> QIODevice * {
            QMutexLocker lock(&mutex);

            attempts++;

            if (missing.contains(name)) {
                *error = QStringLiteral("порт не найден");

                return nullptr;
            }

            auto *port = new FakePort;

            port->open(QIODevice::ReadOnly);
            ports.insert(name, port);
            opened.append({name, baud});

            return port;
        };
    }

    FakePort *port(const QString &name)
    {
        QMutexLocker lock(&mutex);

        return ports.value(name);
    }

    int openCount()
    {
        QMutexLocker lock(&mutex);

        return opened.size();
    }

    /* Переходник выдернули: порта больше нет, открытое устройство закрывается само. */
    void pull(const QString &name)
    {
        FakePort *device = nullptr;

        {
            QMutexLocker lock(&mutex);

            missing.insert(name);
            device = ports.take(name);
        }

        QMetaObject::invokeMethod(device, [device] { device->close(); }, Qt::BlockingQueuedConnection);
    }

    void plugIn(const QString &name)
    {
        QMutexLocker lock(&mutex);

        missing.remove(name);
    }
};

/* Приёмник пачек в потоке теста: копит всё, что пришло. */
struct Sink {
    QObject context;
    QVector<Datagram> received;

    explicit Sink(SourceSet &sources)
    {
        QObject::connect(&sources, &SourceSet::datagrams, &context,
                         [this](const QVector<um::Datagram> &batch) { received += batch; });
    }
};

} // namespace

class TstSourceSet : public QObject
{
    Q_OBJECT

private slots:
    void ioRunsInOwnThread()
    {
        SourceSet sources;
        QString name;
        QThread *thread = nullptr;

        sources.io([&] {
            name = QThread::currentThread()->objectName();
            thread = QThread::currentThread();
        });

        QCOMPARE(name, QStringLiteral("unimon-io"));
        QVERIFY(thread != QThread::currentThread());
        QCOMPARE(sources.writer()->thread(), thread);
        QCOMPARE(sources.udp()->thread(), thread);
        QCOMPARE(sources.hsr()->thread(), thread);
        QCOMPARE(sources.serial()->thread(), thread);
    }

    /* Пачка доходит до приёмника, когда она уже в записи (в начатом блоке файла или на диске). */
    void writerGetsBatchBeforeSinks()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        const QString path = dir.filePath(QStringLiteral("order.umrec"));
        SourceSet sources;
        QObject context;
        QVector<int> inFile;
        int seen = 0;
        bool ok = false;

        sources.io([&] { ok = sources.writer()->open(path, monoNowUs()); });
        QVERIFY(ok);

        connect(&sources, &SourceSet::datagrams, &context, [&](const QVector<um::Datagram> &batch) {
            quint64 records = 0;

            seen += batch.size();
            sources.io([&] { records = sources.writer()->records(); });
            inFile.append(static_cast<int>(records));
        });

        constexpr int kCount = 20;

        for (int i = 0; i < kCount; i++) {
            sources.feed(QByteArray::number(i), 0x0A000001, 1000, 2000, QStringLiteral("host"));
        }

        QTRY_COMPARE(seen, kCount);

        /* К приходу n-й пачки в файле уже не меньше n датаграмм. */
        for (int i = 0; i < inFile.size(); i++) {
            QVERIFY2(inFile[i] >= i + 1, qPrintable(QStringLiteral("пачка %1: в файле %2").arg(i).arg(inFile[i])));
        }

        sources.io([&] { sources.writer()->close(); });
        QCOMPARE(readBack(path).size(), kCount);
    }

    void feedGoesToWriterAndSinks()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        const QString path = dir.filePath(QStringLiteral("feed.umrec"));
        SourceSet sources;
        Sink first(sources);
        Sink second(sources);
        bool ok = false;

        sources.io([&] { ok = sources.writer()->open(path, monoNowUs()); });
        QVERIFY(ok);

        const TimeUs before = monoNowUs();

        sources.feed("one", 0x0A000005, 40000, 12345, QStringLiteral("host"));
        sources.feed("two", 0x0A000006, 40001, 12346, QStringLiteral("own"));

        QTRY_COMPARE(first.received.size(), 2);
        QTRY_COMPARE(second.received.size(), 2);

        sources.io([&] { sources.writer()->close(); });

        QVector<Datagram> stored = readBack(path);

        QCOMPARE(stored.size(), 2);

        for (QVector<Datagram> *list : {&first.received, &second.received, &stored}) {
            QCOMPARE(list->at(0).payload, QByteArray("one"));
            QCOMPARE(list->at(0).srcIp, quint32(0x0A000005));
            QCOMPARE(list->at(0).srcPort, quint16(40000));
            QCOMPARE(list->at(0).dstPort, quint16(12345));
            QCOMPARE(list->at(0).source, QStringLiteral("host"));
            QVERIFY(list->at(0).pcUs >= before);
            QCOMPARE(list->at(1).payload, QByteArray("two"));
            QCOMPARE(list->at(1).source, QStringLiteral("own"));
            QVERIFY(list->at(1).pcUs >= list->at(0).pcUs);
        }
    }

    void udpOpenAndClose()
    {
        SourceSet sources;
        Sink sink(sources);
        QSignalSpy states(&sources, &SourceSet::sourceStateChanged);
        QSignalSpy udpStates(&sources, &SourceSet::udpStateChanged);
        const quint16 port = freePort();

        QVERIFY(port != 0);
        sources.openUdp(port);

        QTRY_COMPARE(states.size(), 1);
        QCOMPARE(states.at(0).at(0).value<um::SourceKind>(), SourceKind::Udp);
        QCOMPARE(states.at(0).at(1).toString(), QString::number(port));
        QCOMPARE(states.at(0).at(2).toBool(), true);
        QVERIFY(states.at(0).at(3).toString().isEmpty());
        QCOMPARE(udpStates.size(), 1);
        QCOMPARE(udpStates.at(0).at(0).toBool(), true);
        QCOMPARE(udpStates.at(0).at(1).value<quint16>(), port);

        bool listening = false;

        sources.io([&] { listening = sources.udp()->isListening(); });
        QVERIFY(listening);

        QUdpSocket sender;

        sender.writeDatagram(QByteArray("ping"), QHostAddress(QHostAddress::LocalHost), port);
        QTRY_COMPARE(sink.received.size(), 1);
        QCOMPARE(sink.received.at(0).payload, QByteArray("ping"));
        QCOMPARE(sink.received.at(0).dstPort, port);

        sources.closeUdp();
        QTRY_COMPARE(states.size(), 2);
        QCOMPARE(states.at(1).at(0).value<um::SourceKind>(), SourceKind::Udp);
        QCOMPARE(states.at(1).at(1).toString(), QString::number(port));
        QCOMPARE(states.at(1).at(2).toBool(), false);
        QVERIFY(states.at(1).at(3).toString().isEmpty());
    }

    void serialFakePort()
    {
        SourceSet sources;
        Sink sink(sources);
        QSignalSpy states(&sources, &SourceSet::sourceStateChanged);
        QSignalSpy serialStates(&sources, &SourceSet::serialStateChanged);
        QSignalSpy stats(&sources, &SourceSet::serialStats);
        FakePort *port = nullptr;

        sources.io([&] { sources.serial()->setStatsIntervalMs(20); });
        sources.serial()->setOpener([&](const QString &name, int, QString *error) -> QIODevice * {
            if (name != QStringLiteral("COM7")) {
                *error = QStringLiteral("нет такого порта");

                return nullptr;
            }

            port = new FakePort;
            port->open(QIODevice::ReadOnly);

            return port;
        });

        /* Отказ - закрытие с ошибкой. */
        sources.openSerial(QStringLiteral("COM99"), 115200);
        QTRY_COMPARE(states.size(), 1);
        QCOMPARE(states.at(0).at(0).value<um::SourceKind>(), SourceKind::Serial);
        QCOMPARE(states.at(0).at(1).toString(), QStringLiteral("COM99"));
        QCOMPARE(states.at(0).at(2).toBool(), false);
        QVERIFY(!states.at(0).at(3).toString().isEmpty());

        sources.openSerial(QStringLiteral("COM7"), 115200);
        QTRY_COMPARE(states.size(), 2);
        QCOMPARE(states.at(1).at(1).toString(), QStringLiteral("COM7"));
        QCOMPARE(states.at(1).at(2).toBool(), true);
        QCOMPARE(serialStates.size(), 2);
        QVERIFY(port != nullptr);

        const QByteArray message("serial-message");

        QMetaObject::invokeMethod(port, [port, message] { port->put(frame(message)); }, Qt::BlockingQueuedConnection);

        QTRY_COMPARE(sink.received.size(), 1);
        QCOMPARE(sink.received.at(0).payload, message);
        QCOMPARE(sink.received.at(0).source, serialSourceLabel(QStringLiteral("COM7")));
        QCOMPARE(sink.received.at(0).srcIp, serialAddress(QStringLiteral("COM7")));

        QTRY_VERIFY(!stats.isEmpty());
        QCOMPARE(stats.last().at(0).toString(), QStringLiteral("COM7"));
        QCOMPARE(stats.last().at(2).value<quint64>(), quint64(1));

        sources.closeSerial(QStringLiteral("COM7"));
        QTRY_COMPARE(states.size(), 3);
        QCOMPARE(states.at(2).at(1).toString(), QStringLiteral("COM7"));
        QCOMPARE(states.at(2).at(2).toBool(), false);
        QVERIFY(states.at(2).at(3).toString().isEmpty());
    }

    /*
     * С переподключением порт, закрывшийся сам, не закрыт, а ждёт: об этом одно
     * сообщение, сколько бы попыток ни было. Вернулся - открыт с той же скоростью,
     * данные идут дальше.
     */
    void serialReconnects()
    {
        SourceSet sources;
        Sink sink(sources);
        Plugs plugs;
        QSignalSpy states(&sources, &SourceSet::sourceStateChanged);
        QSignalSpy serialStates(&sources, &SourceSet::serialStateChanged);
        QSignalSpy waiting(&sources, &SourceSet::sourceWaiting);
        QSignalSpy serialWaiting(&sources, &SourceSet::serialWaiting);
        const QString name = QStringLiteral("COM7");

        sources.serial()->setOpener(plugs.opener());
        sources.setReconnectIntervalMs(20);
        QVERIFY(!sources.autoReconnect());
        sources.setAutoReconnect(true);
        QVERIFY(sources.autoReconnect());

        sources.openSerial(name, 57600);
        QTRY_COMPARE(states.size(), 1);
        QCOMPARE(states.at(0).at(2).toBool(), true);

        plugs.pull(name);
        QTRY_COMPARE(waiting.size(), 1);
        QCOMPARE(waiting.at(0).at(0).value<um::SourceKind>(), SourceKind::Serial);
        QCOMPARE(waiting.at(0).at(1).toString(), name);
        QVERIFY(!waiting.at(0).at(2).toString().isEmpty());
        QCOMPARE(serialWaiting.size(), 1);
        QCOMPARE(serialWaiting.at(0).at(0).toString(), name);

        /* Попытки идут, а сообщений больше нет: ни закрытия, ни повторного ожидания. */
        const int before = plugs.attempts;

        QTRY_VERIFY(plugs.attempts >= before + 3);
        QCOMPARE(states.size(), 1);
        QCOMPARE(waiting.size(), 1);

        bool isWaiting = false;
        bool isOpen = true;

        sources.io([&] {
            isWaiting = sources.isWaiting(SourceKind::Serial, name);
            isOpen = sources.serial()->isOpen(name);
        });
        QVERIFY(isWaiting);
        QVERIFY(!isOpen);

        plugs.plugIn(name);
        QTRY_COMPARE(states.size(), 2);
        QCOMPARE(states.at(1).at(1).toString(), name);
        QCOMPARE(states.at(1).at(2).toBool(), true);
        QVERIFY(states.at(1).at(3).toString().isEmpty());
        QCOMPARE(serialStates.size(), 2);
        QCOMPARE(waiting.size(), 1);

        {
            QMutexLocker lock(&plugs.mutex);

            QCOMPARE(plugs.opened, (QVector<QPair<QString, int>>({{name, 57600}, {name, 57600}})));
        }

        sources.io([&] { isWaiting = sources.isWaiting(SourceKind::Serial, name); });
        QVERIFY(!isWaiting);

        FakePort *port = plugs.port(name);
        const QByteArray message("after-reconnect");

        QMetaObject::invokeMethod(port, [port, message] { port->put(frame(message)); }, Qt::BlockingQueuedConnection);
        QTRY_COMPARE(sink.received.size(), 1);
        QCOMPARE(sink.received.at(0).payload, message);
        QCOMPARE(sink.received.at(0).source, serialSourceLabel(name));

        /* Попытки кончились: порт на месте. */
        const int attempts = plugs.attempts;

        QTest::qWait(100);
        QCOMPARE(plugs.attempts.load(), attempts);

        sources.closeSerial(name);
        QTRY_COMPARE(states.size(), 3);
        QCOMPARE(states.at(2).at(2).toBool(), false);
        QVERIFY(states.at(2).at(3).toString().isEmpty());
    }

    /* Без переподключения - как всегда: закрытие с ошибкой, и порт больше не открывается. */
    void serialWithoutReconnectCloses()
    {
        SourceSet sources;
        Plugs plugs;
        QSignalSpy states(&sources, &SourceSet::sourceStateChanged);
        QSignalSpy waiting(&sources, &SourceSet::sourceWaiting);
        const QString name = QStringLiteral("COM7");

        sources.serial()->setOpener(plugs.opener());
        sources.setReconnectIntervalMs(20);

        sources.openSerial(name, 115200);
        QTRY_COMPARE(states.size(), 1);

        plugs.pull(name);
        QTRY_COMPARE(states.size(), 2);
        QCOMPARE(states.at(1).at(1).toString(), name);
        QCOMPARE(states.at(1).at(2).toBool(), false);
        QVERIFY(!states.at(1).at(3).toString().isEmpty());

        plugs.plugIn(name);
        QTest::qWait(150);
        QCOMPARE(plugs.attempts.load(), 1);
        QCOMPARE(states.size(), 2);
        QVERIFY(waiting.isEmpty());
    }

    /* Закрытие командой отменяет ожидание - по одному порту и всё сразу; о закрытии сообщается без ошибки. */
    void closeCancelsWaiting()
    {
        SourceSet sources;
        Plugs plugs;
        QSignalSpy states(&sources, &SourceSet::sourceStateChanged);
        QSignalSpy waiting(&sources, &SourceSet::sourceWaiting);
        const QStringList names{QStringLiteral("COM7"), QStringLiteral("COM8"), QStringLiteral("COM9")};

        sources.serial()->setOpener(plugs.opener());
        sources.setReconnectIntervalMs(20);
        sources.setAutoReconnect(true);

        for (const QString &name : names) {
            sources.openSerial(name, 9600);
        }

        QTRY_COMPARE(states.size(), 3);

        for (const QString &name : names) {
            plugs.pull(name);
        }

        QTRY_COMPARE(waiting.size(), 3);

        sources.closeSerial(names.at(0));
        QTRY_COMPARE(states.size(), 4);
        QCOMPARE(states.at(3).at(1).toString(), names.at(0));
        QCOMPARE(states.at(3).at(2).toBool(), false);
        QVERIFY(states.at(3).at(3).toString().isEmpty());

        sources.closeAll();
        QTRY_COMPARE(states.size(), 6);

        QStringList closed;

        for (int i = 4; i < 6; i++) {
            closed.append(states.at(i).at(1).toString());
            QCOMPARE(states.at(i).at(2).toBool(), false);
            QVERIFY(states.at(i).at(3).toString().isEmpty());
        }

        closed.sort();
        QCOMPARE(closed, names.mid(1));

        /* Порты вернулись, а их уже никто не ждёт. */
        const int attempts = plugs.attempts;

        for (const QString &name : names) {
            plugs.plugIn(name);
        }

        QTest::qWait(150);
        QCOMPARE(plugs.attempts.load(), attempts);
        QCOMPARE(states.size(), 6);
        QCOMPARE(plugs.openCount(), 3);
    }

    /* Переподключение выключили, пока порт ждал: он закрывается с той ошибкой, с которой отказал. */
    void turningOffClosesWaiting()
    {
        SourceSet sources;
        Plugs plugs;
        QSignalSpy states(&sources, &SourceSet::sourceStateChanged);
        QSignalSpy waiting(&sources, &SourceSet::sourceWaiting);
        const QString name = QStringLiteral("COM7");

        sources.serial()->setOpener(plugs.opener());
        sources.setReconnectIntervalMs(20);
        sources.setAutoReconnect(true);
        sources.openSerial(name, 9600);
        QTRY_COMPARE(states.size(), 1);

        plugs.pull(name);
        QTRY_COMPARE(waiting.size(), 1);

        sources.setAutoReconnect(false);
        QVERIFY(!sources.autoReconnect());
        QTRY_COMPARE(states.size(), 2);
        QCOMPARE(states.at(1).at(2).toBool(), false);
        QCOMPARE(states.at(1).at(3).toString(), waiting.at(0).at(2).toString());

        const int attempts = plugs.attempts;

        plugs.plugIn(name);
        QTest::qWait(150);
        QCOMPARE(plugs.attempts.load(), attempts);
    }

    /*
     * Порт пропал из списка системы, а сам не закрылся: с переподключением он
     * закрывается молча и ждёт, без него - закрывается, как командой.
     */
    void droppedPortWaits()
    {
        SourceSet sources;
        Plugs plugs;
        QSignalSpy states(&sources, &SourceSet::sourceStateChanged);
        QSignalSpy waiting(&sources, &SourceSet::sourceWaiting);

        sources.serial()->setOpener(plugs.opener());
        sources.setReconnectIntervalMs(20);
        sources.setAutoReconnect(true);
        sources.openSerial(QStringLiteral("COM7"), 9600);
        sources.openSerial(QStringLiteral("COM8"), 9600);
        QTRY_COMPARE(states.size(), 2);

        {
            QMutexLocker lock(&plugs.mutex);

            plugs.missing.insert(QStringLiteral("COM7"));
        }

        sources.io([&] { sources.dropSerialNow(QStringLiteral("COM7"), QStringLiteral("порт пропал")); });
        QTRY_COMPARE(waiting.size(), 1);
        QCOMPARE(waiting.at(0).at(1).toString(), QStringLiteral("COM7"));
        QCOMPARE(waiting.at(0).at(2).toString(), QStringLiteral("порт пропал"));

        /* Повторное "пропал" ничего не меняет. */
        sources.io([&] { sources.dropSerialNow(QStringLiteral("COM7"), QStringLiteral("порт пропал")); });

        plugs.plugIn(QStringLiteral("COM7"));
        QTRY_COMPARE(states.size(), 3);
        QCOMPARE(states.at(2).at(1).toString(), QStringLiteral("COM7"));
        QCOMPARE(states.at(2).at(2).toBool(), true);
        QCOMPARE(waiting.size(), 1);

        sources.setAutoReconnect(false);
        sources.io([&] { sources.dropSerialNow(QStringLiteral("COM8"), QStringLiteral("порт пропал")); });
        QTRY_COMPARE(states.size(), 4);
        QCOMPARE(states.at(3).at(1).toString(), QStringLiteral("COM8"));
        QCOMPARE(states.at(3).at(2).toBool(), false);
        QVERIFY(states.at(3).at(3).toString().isEmpty());
        QCOMPARE(waiting.size(), 1);
    }

    /* Набор с открытыми источниками и файлом закрывается сразу, файл после этого целый. */
    void destructorWithOpenSources()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        const QString path = dir.filePath(QStringLiteral("closing.umrec"));
        auto *sources = new SourceSet;
        QSignalSpy states(sources, &SourceSet::sourceStateChanged);
        const quint16 port = freePort();
        bool ok = false;

        QVERIFY(port != 0);
        sources->serial()->setOpener([](const QString &, int, QString *) -> QIODevice * {
            auto *fake = new FakePort;

            fake->open(QIODevice::ReadOnly);

            return fake;
        });

        sources->io([&] { ok = sources->writer()->open(path, monoNowUs()); });
        QVERIFY(ok);
        sources->openUdp(port);
        sources->openSerial(QStringLiteral("COM5"), 9600);
        QTRY_COMPARE(states.size(), 2);

        for (int i = 0; i < 100; i++) {
            sources->feed(QByteArray::number(i), 0, 0, 0, QStringLiteral("host"));
        }

        QElapsedTimer timer;

        timer.start();
        delete sources;
        QVERIFY(timer.elapsed() < 5000);

        /* Всё, что ушло в набор до закрытия, записано, и файл закрыт: его можно стереть. */
        QCOMPARE(readBack(path).size(), 100);
        QVERIFY(QFile::remove(path));
    }
};

QTEST_MAIN(TstSourceSet)

#include "tst_sourceset.moc"
