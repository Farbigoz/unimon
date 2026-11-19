#include "unimon/core/deviceclock.h"

#include <QtTest>

using um::DeviceClock;
using um::TimeUs;

namespace {

constexpr TimeUs kMs = 1000;
constexpr TimeUs kSec = 1000000;

/* Ровный поток: пакет каждые stepMs, часы ПК и устройства идут одинаково. */
void run(DeviceClock &clock, TimeUs &pc, TimeUs &tick, const int packets, const int stepMs = 10)
{
    for (int i = 0; i < packets; i++) {
        pc += stepMs * kMs;
        tick += stepMs * kMs;
        clock.feed(pc, tick);
    }
}

} // namespace

class TestDeviceClock : public QObject
{
    Q_OBJECT

private slots:
    void steadyStreamIsOneSegment()
    {
        DeviceClock clock;
        TimeUs pc = 50 * kSec;
        TimeUs tick = 7000 * kMs;

        const DeviceClock::Stamp first = clock.feed(pc, tick);

        QVERIFY(!first.restarted);
        QCOMPARE(first.dev, 7 * kSec);

        run(clock, pc, tick, 1000);

        QCOMPARE(clock.segments().size(), 1);
        QCOMPARE(clock.restarts(), 0u);
        QCOMPARE(clock.segments()[0].offset, 50 * kSec - 7 * kSec);

        /* Отсчёт по времени устройства ложится на общую ось туда же, где время ПК. */
        QCOMPARE(clock.toAxis(pc, clock.lastDev()), pc);
    }

    void generationIsStableWhileNothingHappens()
    {
        DeviceClock clock;
        TimeUs pc = kSec;
        TimeUs tick = 100 * kMs;

        const quint32 generation = clock.feed(pc, tick).generation;

        for (int i = 0; i < 100; i++) {
            pc += 10 * kMs;
            tick += 10 * kMs;
            QCOMPARE(clock.feed(pc, tick).generation, generation);
        }
    }

    void offsetIsRefinedByEarlyPackets()
    {
        DeviceClock clock;
        TimeUs pc = 10 * kSec;
        TimeUs tick = 1000 * kMs;

        /* Первый пакет задержался на 40 мс, следующие пришли вовремя. */
        clock.feed(pc + 40 * kMs, tick);
        QCOMPARE(clock.segments()[0].offset, 9 * kSec + 40 * kMs);

        run(clock, pc, tick, 10);
        QCOMPARE(clock.segments()[0].offset, 9 * kSec);

        /* И позже пакет, дошедший быстрее прежних, уточняет сдвиг вниз. */
        run(clock, pc, tick, 200);
        pc += 10 * kMs;
        tick += 15 * kMs;
        clock.feed(pc, tick);
        QCOMPARE(clock.segments()[0].offset, 9 * kSec - 5 * kMs);
    }

    void latePacketsDoNotRaiseOffset()
    {
        DeviceClock clock;
        TimeUs pc = 10 * kSec;
        TimeUs tick = 1000 * kMs;

        clock.feed(pc, tick);
        run(clock, pc, tick, 100);

        const TimeUs offset = clock.segments()[0].offset;

        /* 20 с каждый второй пакет опаздывает на 30 мс: вовремя пришедшие держат сдвиг на месте. */
        for (int i = 0; i < 2000; i++) {
            pc += 10 * kMs;
            tick += 10 * kMs;
            clock.feed(pc + ((i % 2) ? 30 * kMs : 0), tick);
        }

        QCOMPARE(clock.segments()[0].offset, offset);
        QCOMPARE(clock.restarts(), 0u);
    }

    void offsetFollowsSlowDeviceClock()
    {
        DeviceClock clock;
        TimeUs pc = 100 * kSec;
        TimeUs tick = 1000 * kMs;

        clock.feed(pc, tick);

        /* 20 часов, 10 пакетов в секунду, часы устройства отстают на 100 ppm: набегает 7,2 с. */
        for (int i = 1; i <= 720000; i++) {
            pc += 100 * kMs;
            tick += 100 * kMs;

            if (i % 100 == 0) {
                tick -= kMs;
            }

            if (clock.feed(pc, tick).restarted) {
                QFAIL("уход кварца принят за перезапуск");
            }
        }

        QCOMPARE(clock.segments().size(), 1);

        /* Свежий отсчёт по времени устройства стоит у текущего момента, а не в 7 с от него. */
        const TimeUs lag = pc - clock.toAxis(pc, clock.lastDev());

        QVERIFY2(lag >= 0 && lag < 2 * kMs, qPrintable(QString::number(lag)));
    }

    void timeGoingBackwardsIsRestart()
    {
        DeviceClock clock;
        TimeUs pc = 100 * kSec;
        TimeUs tick = 500000 * kMs;

        clock.feed(pc, tick);
        run(clock, pc, tick, 100);

        const quint32 before = clock.feed(pc + 10 * kMs, tick + 10 * kMs).generation;

        pc += 900 * kMs;

        const DeviceClock::Stamp stamp = clock.feed(pc, 3 * kMs);

        QVERIFY(stamp.restarted);
        QVERIFY(stamp.generation != before);
        QCOMPARE(stamp.dev, 3 * kMs);
        QCOMPARE(clock.restarts(), 1u);
        QCOMPARE(clock.segments().size(), 2);

        const um::ClockSegment &seg = clock.segments().last();

        QCOMPARE(seg.epoch, 1u);
        QCOMPARE(seg.startPc, pc);
        QCOMPARE(seg.offset, pc - 3 * kMs);

        /* Старые отсчёты остаются в старой эпохе, новые встают правее. */
        QCOMPARE(clock.segmentAt(pc - kSec), 0);
        QCOMPARE(clock.segmentAt(pc), 1);
        QCOMPARE(clock.toAxis(pc, stamp.dev), pc);
    }

    void restartSoonAfterBootIsDetected()
    {
        DeviceClock clock;
        TimeUs pc = 100 * kSec;
        TimeUs tick = 0;

        clock.feed(pc, tick);
        run(clock, pc, tick, 50); // устройство прожило полсекунды

        pc += 300 * kMs;
        QVERIFY(clock.feed(pc, 0).restarted);
        QCOMPARE(clock.restarts(), 1u);
    }

    void silenceStartsNewSegmentOfSameEpoch()
    {
        DeviceClock clock;
        TimeUs pc = 100 * kSec;
        TimeUs tick = 60000 * kMs;

        clock.feed(pc, tick);
        run(clock, pc, tick, 100);

        const TimeUs endPc = pc;
        const quint32 before = clock.feed(pc, tick).generation;

        /* Кабель вынули на 5 с: часы устройства шли всё это время. */
        pc += 5 * kSec;
        tick += 5000 * kMs;

        const DeviceClock::Stamp stamp = clock.feed(pc, tick);

        QVERIFY(!stamp.restarted);
        QVERIFY(stamp.generation != before);
        QCOMPARE(clock.restarts(), 0u);
        QCOMPARE(clock.segments().size(), 2);
        QCOMPARE(clock.segments()[0].endPc, endPc);
        QCOMPARE(clock.segments()[1].startPc, pc);
        QCOMPARE(clock.segments()[1].epoch, 0u);
        QCOMPARE(clock.segments()[1].offset, clock.segments()[0].offset);
    }

    void delayedBurstIsNotRestart()
    {
        DeviceClock clock;
        TimeUs pc = 100 * kSec;
        TimeUs tick = 60000 * kMs;

        clock.feed(pc, tick);
        run(clock, pc, tick, 200);

        const TimeUs offset = clock.segments()[0].offset;

        /* ПК "замер" на 2 с: 200 пакетов пришли разом с одной меткой приёма. */
        pc += 2 * kSec;

        for (int i = 0; i < 200; i++) {
            tick += 10 * kMs;
            QVERIFY(!clock.feed(pc, tick).restarted);
        }

        run(clock, pc, tick, 300);

        QCOMPARE(clock.restarts(), 0u);
        QCOMPARE(clock.segments().size(), 1);
        QCOMPARE(clock.segments()[0].offset, offset);
    }

    void restartHiddenByPacketLossIsDetected()
    {
        DeviceClock clock;
        TimeUs pc = 100 * kSec;
        TimeUs tick = 2000 * kMs;

        clock.feed(pc, tick);
        run(clock, pc, tick, 100); // устройство прожило 3 с

        /*
         * 10 с без пакетов, за это время устройство перезапустилось и успело
         * проработать 5 с: его время больше прежнего, назад оно не уходило.
         */
        pc += 10 * kSec;
        tick = 5 * kSec;

        const TimeUs restartPc = pc;
        bool restarted = clock.feed(pc, tick).restarted;

        QVERIFY(!restarted); // одного пакета мало: это могла быть задержка

        for (int i = 0; i < 150 && !restarted; i++) {
            pc += 10 * kMs;
            tick += 10 * kMs;
            restarted = clock.feed(pc, tick).restarted;
        }

        QVERIFY(restarted);
        QCOMPARE(clock.restarts(), 1u);

        /* Новая эпоха начинается с первого пакета после тишины, а не с момента подтверждения. */
        const int index = clock.segmentAt(restartPc);

        QCOMPARE(clock.segments()[index].epoch, 1u);
        QCOMPARE(clock.segments()[index].startPc, restartPc);
        QCOMPARE(clock.segments()[index].offset, restartPc - 5 * kSec);
        QCOMPARE(clock.segments()[index - 1].epoch, 0u);

        run(clock, pc, tick, 500);
        QCOMPARE(clock.restarts(), 1u);
    }

    void crystalDriftIsNotRestart()
    {
        DeviceClock clock;
        TimeUs pc = 100 * kSec;
        TimeUs tick = 1000 * kMs;

        clock.feed(pc, tick);

        /* 20 часов, пакет в секунду, часы устройства спешат на 100 ppm: набегает 7 с. */
        for (int i = 1; i <= 72000; i++) {
            pc += kSec;
            tick += 1000 * kMs;

            if (i % 10 == 0) {
                tick += 1 * kMs;
            }

            QVERIFY(!clock.feed(pc, tick).restarted);
        }

        QCOMPARE(clock.restarts(), 0u);
        QCOMPARE(clock.segments().size(), 1);

        /* Сдвиг шёл следом: свежий отсчёт стоит ровно на текущем моменте, а не в 7 с правее. */
        QCOMPARE(clock.toAxis(pc, clock.lastDev()), pc);
    }

    void hugeDeviceTimeIsNotSpecial()
    {
        TimeUs pc = 100 * kSec;

        /* Больше 2^32 мкс (71 мин) и больше 2^32 мс (49 суток): никаких переполнений. */
        for (const TimeUs start : {(TimeUs(1) << 32) + 12345, (TimeUs(1) << 32) * 1000 + 777, TimeUs(1) << 50}) {
            DeviceClock c;
            TimeUs dev = start;

            const DeviceClock::Stamp first = c.feed(pc, dev);

            QVERIFY(!first.restarted);
            QCOMPARE(first.dev, start);

            run(c, pc, dev, 1000);

            QCOMPARE(c.restarts(), 0u);
            QCOMPARE(c.segments().size(), 1);
            QCOMPARE(c.lastDev(), dev);
            QCOMPARE(c.segments()[0].offset, pc - dev);
            QCOMPARE(c.toAxis(pc, c.lastDev()), pc);

            /* Откат больше допуска и здесь перезапуск. */
            pc += 900 * kMs;
            QVERIFY(c.feed(pc, start / 2).restarted);
            QCOMPARE(c.restarts(), 1u);
        }
    }
};

QTEST_APPLESS_MAIN(TestDeviceClock)
#include "tst_deviceclock.moc"
