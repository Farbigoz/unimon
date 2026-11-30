// Ввод сигналов программой-хостом (HostFeed) и часы хоста (Registry::setHostClock).
#include "unimon/app/waveformview.h"
#include "unimon/core/hostfeed.h"
#include "unimon/core/registry.h"
#include "unimon/core/value.h"

#include <QtTest>

using namespace um;

namespace {

SignalDesc enumDesc()
{
    auto dict = std::make_shared<EnumDict>();
    dict->names = {{0, QStringLiteral("отпущен")}, {1, QStringLiteral("притянут")}};
    SignalDesc d;
    d.kind = ValueKind::Enum;
    d.bitWidth = 2;
    d.dict = dict;
    return d;
}

SignalDesc floatDesc(const QString &unit)
{
    SignalDesc d;
    d.kind = ValueKind::Float;
    d.bitWidth = 64;
    d.unit = unit;
    return d;
}

} // namespace

class TstHostFeed : public QObject
{
    Q_OBJECT

private slots:
    void hostClock()
    {
        Registry r;
        r.setHostClock(5000, true);
        QVERIFY(r.hostClock());
        QVERIFY(r.clockRunning());
        QCOMPARE(r.now(), TimeUs(5000));

        // Пауза: время стоит там, где его оставил хост.
        r.setHostClock(7000, false);
        QVERIFY(!r.clockRunning());
        QCOMPARE(r.now(), TimeUs(7000));

        // Обычный захват возвращает часы ПК.
        r.startClock(monoNowUs());
        QVERIFY(!r.hostClock());
        QVERIFY(r.now() >= 0 && r.now() < 1000000);

        r.setHostClock(1, true);
        r.reset();
        QVERIFY(!r.hostClock());
        QCOMPARE(r.now(), TimeUs(0));
    }

    void valuesOnModelTime()
    {
        Registry r;
        HostFeed feed(&r);
        const int arm = feed.defineSignal(QStringLiteral("Новая"), QStringLiteral("Р1"), QStringLiteral("якорь"), enumDesc());
        const int cur = feed.defineSignal(QStringLiteral("Новая"), QStringLiteral("Р1"), QStringLiteral("ток"), floatDesc(QStringLiteral("А")));
        QCOMPARE(r.findSignal(QStringLiteral("Новая/Р1/якорь")), arm);

        feed.set(arm, 0, 0);
        feed.setNumber(cur, 0, 0.0);
        // Модельное время идёт шагами по 100 мс; значение меняется на 150 мс.
        for (TimeUs t = 100000; t <= 5000000; t += 100000) {
            if (t == 200000) {
                feed.set(arm, 150000, 1);
                feed.setNumber(cur, 150000, 0.0167);
            }
            feed.advance(t, true);
        }

        const SignalSeries &s = r.signal(arm).series;
        QCOMPARE(s.size(), 2);
        QCOMPARE(s.pcAt(1), TimeUs(150000));
        QCOMPARE(s.devAt(1), TimeUs(150000));
        QCOMPARE(s.valueAt(1), qint64(1));
        QCOMPARE(decodeDouble(r.signal(cur).series.lastValue()), 0.0167);

        // Значения не менялись дольше паузы молчания, но устройство живо всё время: один сегмент до "сейчас".
        const DeviceClock &clock = r.device(r.group(r.signal(arm).group).device).clock;
        QCOMPARE(clock.segments().size(), 1);
        QCOMPARE(clock.segments().last().endPc, TimeUs(5000000));
        QCOMPARE(r.now(), TimeUs(5000000));
        QVERIFY(r.clockRunning());
        QCOMPARE(feed.lastTime(), TimeUs(5000000));
    }

    void resetStartsOver()
    {
        Registry r;
        HostFeed feed(&r);
        int arm = feed.defineSignal(QStringLiteral("А"), QStringLiteral("Р"), QStringLiteral("якорь"), enumDesc());
        feed.set(arm, 0, 1);
        feed.advance(2000000, false);

        r.reset();
        QCOMPARE(feed.lastTime(), TimeUs(0));
        arm = feed.defineSignal(QStringLiteral("А"), QStringLiteral("Р"), QStringLiteral("якорь"), enumDesc());
        feed.set(arm, 0, 0);
        feed.advance(100000, true);
        QCOMPARE(r.signal(arm).series.size(), 1);
        QCOMPARE(r.device(0).clock.segments().size(), 1);
    }

    void waveformFollowsHostClock()
    {
        Registry r;
        HostFeed feed(&r);
        const int arm = feed.defineSignal(QStringLiteral("Новая"), QStringLiteral("Р1"), QStringLiteral("якорь"), enumDesc());
        feed.set(arm, 0, 0);
        feed.advance(0, true);

        WaveformView view(&r);
        view.resize(800, 300);
        view.addSignals({QStringLiteral("Новая/Р1/якорь")});
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QCOMPARE(view.tracePaths(), QStringList{QStringLiteral("Новая/Р1/якорь")});

        feed.set(arm, 300000, 1);
        feed.advance(1000000, true);
        QTest::qWait(100); // несколько кадров: окно едет за часами хоста
        feed.advance(1000000, false);
        QTest::qWait(50);
        QCOMPARE(r.now(), TimeUs(1000000));
        QVERIFY(!view.grab().isNull());
    }
};

QTEST_MAIN(TstHostFeed)
#include "tst_hostfeed.moc"
