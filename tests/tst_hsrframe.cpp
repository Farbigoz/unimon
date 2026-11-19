#include "unimon/proto/hsrframe.h"

#include <QtTest>

#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

void put16(Bytes &out, const uint16_t v)
{
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}

/* Кадр Ethernet с датаграммой UDP; при withTag между ними стоит HSR-тег. */
Bytes makeFrame(const bool withTag, const uint16_t seq, const Bytes &payload, const uint8_t protocol = 17,
                const uint16_t fragment = 0)
{
    Bytes f = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x02, 0x00, 0x00, 0x00, 0x00, 0x07};

    if (withTag) {
        put16(f, hsr::kEtherTypeHsr);
        put16(f, 0x1000);
        put16(f, seq);
    }

    put16(f, hsr::kEtherTypeIpv4);

    f.push_back(0x45);
    f.push_back(0);
    put16(f, static_cast<uint16_t>(20 + 8 + payload.size()));
    put16(f, 0);
    put16(f, fragment);
    f.push_back(64);
    f.push_back(protocol);
    put16(f, 0);
    f.insert(f.end(), {192, 168, 0, 7});
    f.insert(f.end(), {192, 168, 0, 255});

    put16(f, 40000);
    put16(f, 12345);
    put16(f, static_cast<uint16_t>(8 + payload.size()));
    put16(f, 0);
    f.insert(f.end(), payload.begin(), payload.end());

    return f;
}

} // namespace

class TestHsrFrame : public QObject
{
    Q_OBJECT

private slots:
    void taggedFrameIsUnwrapped()
    {
        const Bytes payload = {0xD5, 0xB7, 1, 2, 3};
        const Bytes frame = makeFrame(true, 0x1234, payload);
        hsr::UdpFrame out;

        QVERIFY(hsr::parseUdpFrame(frame.data(), frame.size(), out));
        QVERIFY(out.hasHsrTag);
        QCOMPARE(int(out.hsrSeq), 0x1234);
        QCOMPARE(out.srcIp, 0xC0A80007u);
        QCOMPARE(out.dstIp, 0xC0A800FFu);
        QCOMPARE(int(out.srcPort), 40000);
        QCOMPARE(int(out.dstPort), 12345);
        QCOMPARE(out.payloadSize, payload.size());
        QCOMPARE(int(out.payload[0]), 0xD5);
        QCOMPARE(int(out.payload[4]), 3);
        QCOMPARE(int(out.srcMac[0]), 0x02);
        QCOMPARE(int(out.srcMac[5]), 0x07);
    }

    void plainFrameIsAccepted()
    {
        const Bytes frame = makeFrame(false, 0, {1, 2});
        hsr::UdpFrame out;

        QVERIFY(hsr::parseUdpFrame(frame.data(), frame.size(), out));
        QVERIFY(!out.hasHsrTag);
        QCOMPARE(out.payloadSize, size_t(2));
    }

    void foreignFramesAreRejected()
    {
        hsr::UdpFrame out;

        const Bytes tcp = makeFrame(true, 1, {1, 2}, 6);
        QVERIFY(!hsr::parseUdpFrame(tcp.data(), tcp.size(), out));

        const Bytes fragment = makeFrame(true, 1, {1, 2}, 17, 0x2000);
        QVERIFY(!hsr::parseUdpFrame(fragment.data(), fragment.size(), out));

        const Bytes whole = makeFrame(true, 1, {1, 2});
        QVERIFY(!hsr::parseUdpFrame(whole.data(), 30, out));
        QVERIFY(!hsr::parseUdpFrame(whole.data(), 10, out));
    }

    void truncatedCaptureShortensPayload()
    {
        const Bytes frame = makeFrame(true, 1, {1, 2, 3, 4, 5, 6});
        hsr::UdpFrame out;

        QVERIFY(hsr::parseUdpFrame(frame.data(), frame.size() - 2, out));
        QCOMPARE(out.payloadSize, size_t(4));
    }

    void duplicatesAreDroppedWithinWindow()
    {
        const uint8_t macA[6] = {2, 0, 0, 0, 0, 1};
        const uint8_t macB[6] = {2, 0, 0, 0, 0, 2};
        hsr::Deduplicator dedup(500000, 8192);

        QVERIFY(!dedup.isDuplicate(macA, 10, 1000));
        QVERIFY(dedup.isDuplicate(macA, 10, 2000));

        /* Другой узел и другой номер - это другие кадры. */
        QVERIFY(!dedup.isDuplicate(macB, 10, 2000));
        QVERIFY(!dedup.isDuplicate(macA, 11, 2000));

        /* Номер повторился после переполнения счётчика: окно давно прошло. */
        QVERIFY(!dedup.isDuplicate(macA, 10, 1000 + 600000));
    }

    void tableDoesNotGrowForever()
    {
        const uint8_t mac[6] = {2, 0, 0, 0, 0, 1};
        hsr::Deduplicator dedup(500000, 16);

        for (int i = 0; i < 1000; i++) {
            QVERIFY(!dedup.isDuplicate(mac, static_cast<uint16_t>(i), i * 100000));
        }

        QVERIFY(dedup.isDuplicate(mac, 999, 999 * 100000 + 1));
    }
};

QTEST_APPLESS_MAIN(TestHsrFrame)
#include "tst_hsrframe.moc"
