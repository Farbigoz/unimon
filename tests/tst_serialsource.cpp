#include "unimon/io/serialsource.h"

#include "udiag/udiag_frame.hpp"

#include <QPointer>
#include <QSignalSpy>
#include <QtTest>

#include <vector>

using um::Datagram;
using um::SerialSource;

namespace {

/* Последовательное устройство без порта: тест кладёт байты и получает readyRead. */
class FakeDevice : public QIODevice
{
public:
    explicit FakeDevice(QObject *parent = nullptr) : QIODevice(parent) { open(QIODevice::ReadOnly); }

    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return m_buffer.size() + QIODevice::bytesAvailable(); }

    void push(const QByteArray &bytes)
    {
        m_buffer.append(bytes);
        emit readyRead();
    }

    /* Устройство "пропало" само. */
    void vanish() { close(); }

protected:
    qint64 readData(char *data, qint64 maxSize) override
    {
        const qint64 n = qMin<qint64>(maxSize, m_buffer.size());

        memcpy(data, m_buffer.constData(), static_cast<size_t>(n));
        m_buffer.remove(0, static_cast<int>(n));

        return n;
    }

    qint64 writeData(const char *, qint64) override { return -1; }

private:
    QByteArray m_buffer;
};

/* Кадр от настоящей библиотеки отправителя. */
QByteArray frameOf(const QByteArray &message)
{
    QByteArray out;

    udiag::frame_write(reinterpret_cast<const uint8_t *>(message.constData()), static_cast<size_t>(message.size()),
                       [&out](const uint8_t b) { out.append(static_cast<char>(b)); });

    return out;
}

QByteArray sampleMessage(const int n)
{
    QByteArray m("UDG2-test-");

    m.append(static_cast<char>(n));
    m.append(QByteArray(1, '\0')); // нули внутри сообщения - обычное дело
    m.append(QByteArray(20, static_cast<char>(0x40 + n)));

    return m;
}

} // namespace

class TstSerialSource : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { um::registerDatagramTypes(); }

    void init()
    {
        m_source = new SerialSource;
        m_devices.clear();
        m_failOpen = false;

        m_source->setStatsIntervalMs(20);
        m_source->setOpener([this](const QString &port, int, QString *error) -> QIODevice * {
            if (m_failOpen) {
                *error = QStringLiteral("доступ запрещён");
                return nullptr;
            }

            auto *dev = new FakeDevice;

            m_devices[port] = dev;
            return dev;
        });
    }

    void cleanup()
    {
        delete m_source;
        m_source = nullptr;
    }

    void wholeMessage()
    {
        QSignalSpy spy(m_source, &SerialSource::datagrams);

        m_source->openPort(QStringLiteral("COM1"), 115200);
        QVERIFY(m_source->isOpen(QStringLiteral("COM1")));

        const QByteArray msg = sampleMessage(1);

        m_devices["COM1"]->push(frameOf(msg));

        QCOMPARE(spy.count(), 1);

        const auto batch = spy.at(0).at(0).value<um::DatagramBatch>();

        QCOMPARE(batch.size(), 1);
        QCOMPARE(batch[0].payload, msg);
    }

    void byteByByte()
    {
        QSignalSpy spy(m_source, &SerialSource::datagrams);

        m_source->openPort(QStringLiteral("COM1"), 115200);

        const QByteArray msg = sampleMessage(2);
        const QByteArray frame = frameOf(msg);

        for (const char c : frame) {
            m_devices["COM1"]->push(QByteArray(1, c));
        }

        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).value<um::DatagramBatch>().at(0).payload, msg);
    }

    void severalFramesOneBatch()
    {
        QSignalSpy spy(m_source, &SerialSource::datagrams);

        m_source->openPort(QStringLiteral("COM1"), 115200);

        QByteArray chunk;

        for (int i = 0; i < 3; i++) {
            chunk += frameOf(sampleMessage(i));
        }

        m_devices["COM1"]->push(chunk);

        QCOMPARE(spy.count(), 1);

        const auto batch = spy.at(0).at(0).value<um::DatagramBatch>();

        QCOMPARE(batch.size(), 3);

        for (int i = 0; i < 3; i++) {
            QCOMPARE(batch[i].payload, sampleMessage(i));
            QCOMPARE(batch[i].pcUs, batch[0].pcUs); // одна метка на пробуждение
        }
    }

    void datagramFields()
    {
        QSignalSpy spy(m_source, &SerialSource::datagrams);

        m_source->openPort(QStringLiteral("COM7"), 9600);
        m_devices["COM7"]->push(frameOf(sampleMessage(5)));

        QCOMPARE(spy.count(), 1);

        const Datagram d = spy.at(0).at(0).value<um::DatagramBatch>().at(0);

        QCOMPARE(d.source, QStringLiteral("com:COM7"));
        QCOMPARE(d.srcIp, um::serialAddress(QStringLiteral("COM7")));
        QCOMPARE(d.srcPort, quint16(0));
        QCOMPARE(d.dstPort, quint16(0));
        QCOMPARE(d.payload, sampleMessage(5));
        QVERIFY(d.pcUs > 0);
    }

    void corruptedFrameIsCounted()
    {
        QSignalSpy spy(m_source, &SerialSource::datagrams);
        QSignalSpy stats(m_source, &SerialSource::portStats);

        m_source->openPort(QStringLiteral("COM1"), 115200);

        /* Синхронизация: до первого нуля испорченное не считается. */
        QByteArray bad = frameOf(sampleMessage(1));

        bad[5] = static_cast<char>(bad[5] ^ 0x55); // портим середину, не ноль

        QByteArray stream = QByteArray(1, '\0') + bad + frameOf(sampleMessage(2));

        m_devices["COM1"]->push(stream);

        QCOMPARE(spy.count(), 1);

        const auto batch = spy.at(0).at(0).value<um::DatagramBatch>();

        QCOMPARE(batch.size(), 1);
        QCOMPARE(batch[0].payload, sampleMessage(2));

        QTRY_VERIFY(stats.count() >= 1);
        QCOMPARE(stats.last().at(2).toULongLong(), quint64(1));
        QCOMPARE(stats.last().at(3).toULongLong(), quint64(1));
    }

    void garbageBeforeFirstZeroIsNotAnError()
    {
        QSignalSpy spy(m_source, &SerialSource::datagrams);
        QSignalSpy stats(m_source, &SerialSource::portStats);

        m_source->openPort(QStringLiteral("COM1"), 115200);

        /* Подключились посреди кадра: хвост чужого кадра, ноль, потом целый кадр. */
        QByteArray tail = frameOf(sampleMessage(1));

        tail.remove(0, 7);
        m_devices["COM1"]->push(tail + frameOf(sampleMessage(2)));

        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).value<um::DatagramBatch>().at(0).payload, sampleMessage(2));

        QTRY_VERIFY(stats.count() >= 1);
        QCOMPARE(stats.last().at(3).toULongLong(), quint64(0));
    }

    void twoPortsDoNotMix()
    {
        QSignalSpy spy(m_source, &SerialSource::datagrams);

        m_source->openPort(QStringLiteral("COM1"), 115200);
        m_source->openPort(QStringLiteral("COM2"), 115200);

        const QByteArray a = frameOf(sampleMessage(1));
        const QByteArray b = frameOf(sampleMessage(2));

        /* Кадры режутся пополам и приходят вперемешку: декодеры у портов свои. */
        m_devices["COM1"]->push(a.left(10));
        m_devices["COM2"]->push(b.left(10));
        m_devices["COM1"]->push(a.mid(10));
        m_devices["COM2"]->push(b.mid(10));

        QCOMPARE(spy.count(), 2);

        const Datagram first = spy.at(0).at(0).value<um::DatagramBatch>().at(0);
        const Datagram second = spy.at(1).at(0).value<um::DatagramBatch>().at(0);

        QCOMPARE(first.source, QStringLiteral("com:COM1"));
        QCOMPARE(first.payload, sampleMessage(1));
        QCOMPARE(second.source, QStringLiteral("com:COM2"));
        QCOMPARE(second.payload, sampleMessage(2));
        QVERIFY(first.srcIp != second.srcIp);
    }

    void openFailure()
    {
        QSignalSpy state(m_source, &SerialSource::portStateChanged);

        m_failOpen = true;
        m_source->openPort(QStringLiteral("COM9"), 115200);

        QCOMPARE(state.count(), 1);
        QCOMPARE(state.at(0).at(0).toString(), QStringLiteral("COM9"));
        QCOMPARE(state.at(0).at(1).toBool(), false);
        QCOMPARE(state.at(0).at(2).toString(), QStringLiteral("доступ запрещён"));
        QVERIFY(!m_source->isOpen(QStringLiteral("COM9")));
    }

    void openReportsState()
    {
        QSignalSpy state(m_source, &SerialSource::portStateChanged);

        m_source->openPort(QStringLiteral("COM1"), 115200);

        QCOMPARE(state.count(), 1);
        QCOMPARE(state.at(0).at(1).toBool(), true);
        QVERIFY(state.at(0).at(2).toString().isEmpty());
    }

    void deviceVanishes()
    {
        m_source->openPort(QStringLiteral("COM1"), 115200);

        QSignalSpy state(m_source, &SerialSource::portStateChanged);

        m_devices["COM1"]->vanish();

        QCOMPARE(state.count(), 1);
        QCOMPARE(state.at(0).at(0).toString(), QStringLiteral("COM1"));
        QCOMPARE(state.at(0).at(1).toBool(), false);
        QVERIFY(!state.at(0).at(2).toString().isEmpty());
        QVERIFY(!m_source->isOpen(QStringLiteral("COM1")));

        /* Устройство удаляется отложенно, а не в собственном сигнале. */
        QPointer<FakeDevice> dev = m_devices["COM1"];

        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(dev.isNull());
    }

    void closePortReportsFinalStats()
    {
        m_source->setStatsIntervalMs(100000); // таймер не успеет: счёт придёт при закрытии
        m_source->openPort(QStringLiteral("COM1"), 115200);

        const QByteArray frame = frameOf(sampleMessage(1));

        m_devices["COM1"]->push(frame);

        QSignalSpy stats(m_source, &SerialSource::portStats);
        QSignalSpy state(m_source, &SerialSource::portStateChanged);

        m_source->closePort(QStringLiteral("COM1"));

        QCOMPARE(stats.count(), 1);
        QCOMPARE(stats.at(0).at(1).toULongLong(), quint64(frame.size()));
        QCOMPARE(state.count(), 1);
        QCOMPARE(state.at(0).at(1).toBool(), false);
        QVERIFY(state.at(0).at(2).toString().isEmpty());
        QVERIFY(!m_source->isOpen(QStringLiteral("COM1")));
    }

    void closeUnopenedIsSilent()
    {
        QSignalSpy state(m_source, &SerialSource::portStateChanged);
        QSignalSpy stats(m_source, &SerialSource::portStats);

        m_source->closePort(QStringLiteral("COM99"));
        m_source->closeAll();

        QCOMPARE(state.count(), 0);
        QCOMPARE(stats.count(), 0);
    }

    void closeAllClosesEverything()
    {
        m_source->openPort(QStringLiteral("COM1"), 115200);
        m_source->openPort(QStringLiteral("COM2"), 115200);

        QSignalSpy state(m_source, &SerialSource::portStateChanged);

        m_source->closeAll();

        QCOMPARE(state.count(), 2);
        QVERIFY(!m_source->isOpen(QStringLiteral("COM1")));
        QVERIFY(!m_source->isOpen(QStringLiteral("COM2")));
    }

    void statsAreReportedOnceUntilChanged()
    {
        QSignalSpy stats(m_source, &SerialSource::portStats);

        m_source->openPort(QStringLiteral("COM1"), 115200);

        /* Пока ничего не приходило - ничего и не сообщается. */
        QTest::qWait(80);
        QCOMPARE(stats.count(), 0);

        const QByteArray frame = frameOf(sampleMessage(1));

        m_devices["COM1"]->push(frame + frame);

        QTRY_COMPARE(stats.count(), 1);
        QCOMPARE(stats.at(0).at(0).toString(), QStringLiteral("COM1"));
        QCOMPARE(stats.at(0).at(1).toULongLong(), quint64(frame.size() * 2));
        QCOMPARE(stats.at(0).at(2).toULongLong(), quint64(2));
        QCOMPARE(stats.at(0).at(3).toULongLong(), quint64(0));

        /* Без изменений - тишина. */
        QTest::qWait(100);
        QCOMPARE(stats.count(), 1);

        m_devices["COM1"]->push(frame);

        QTRY_COMPARE(stats.count(), 2);
        QCOMPARE(stats.at(1).at(2).toULongLong(), quint64(3));
    }

    void reopenSamePort()
    {
        m_source->openPort(QStringLiteral("COM1"), 9600);

        QPointer<FakeDevice> first = m_devices["COM1"];
        const QByteArray frame = frameOf(sampleMessage(1));

        /* Начатый кадр старого соединения не должен испортить новое. */
        first->push(frame.left(8));

        QSignalSpy state(m_source, &SerialSource::portStateChanged);
        QSignalSpy spy(m_source, &SerialSource::datagrams);

        m_source->openPort(QStringLiteral("COM1"), 115200);

        QVERIFY(m_source->isOpen(QStringLiteral("COM1")));
        QVERIFY(m_devices["COM1"] != first.data());
        QCOMPARE(state.last().at(1).toBool(), true);

        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(first.isNull());

        m_devices["COM1"]->push(QByteArray(1, '\0') + frame);

        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).value<um::DatagramBatch>().at(0).payload, sampleMessage(1));
    }

    void listPortsDoesNotCrash()
    {
        QString error;
        const auto ports = SerialSource::listPorts(&error);

        for (const auto &p : ports) {
            QVERIFY(!p.id.isEmpty());
            QVERIFY(p.description.startsWith(p.id));
        }

        SerialSource::listPorts();
    }

private:
    SerialSource *m_source = nullptr;
    QHash<QString, FakeDevice *> m_devices;
    bool m_failOpen = false;
};

QTEST_GUILESS_MAIN(TstSerialSource)
#include "tst_serialsource.moc"
