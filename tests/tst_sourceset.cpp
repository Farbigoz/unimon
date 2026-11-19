/*
 * Набор источников: поток ввода-вывода, порядок "сначала запись, потом разбор",
 * feed, сигналы состояния и закрытие с открытыми источниками.
 */

#include "unimon/io/archivewriter.h"
#include "unimon/io/hsrsource.h"
#include "unimon/io/serialsource.h"
#include "unimon/io/sourceset.h"
#include "unimon/io/udpsource.h"

#include "udiag/udiag_frame.hpp"

#include <QElapsedTimer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUdpSocket>
#include <QtTest>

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

    /* Пачка доходит до приёмника, когда она уже в файле. */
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
            seen += batch.size();
            inFile.append(readBack(path).size());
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
