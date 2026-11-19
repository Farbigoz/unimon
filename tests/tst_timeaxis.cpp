#include "unimon/app/timeaxis.h"

#include <QDateTime>
#include <QFont>
#include <QtTest>

using namespace um;

namespace {

constexpr TimeUs kMs = 1000;
constexpr TimeUs kSec = 1000 * kMs;

TimeAxis axisOf(const TimeUs start, const TimeUs span)
{
    TimeAxis axis;

    axis.setStart(start);
    axis.setSpan(span);

    return axis;
}

/* Реальное время с началом захвата в местное время суток day, time. */
LabelClock wallClockAt(const QDate &day, const QTime &time)
{
    LabelClock clock;

    clock.wall = true;
    clock.originWallMs = QDateTime(day, time).toMSecsSinceEpoch();

    return clock;
}

} // namespace

class TestTimeAxis : public QObject
{
    Q_OBJECT

private slots:
    void defaults()
    {
        const TimeAxis axis;

        QCOMPARE(axis.start(), TimeUs(0));
        QCOMPARE(axis.span(), 10 * kSec);
        QCOMPARE(axis.end(), 10 * kSec);
        QCOMPARE(axis.middle(), 5 * kSec);
    }

    void spanIsBounded()
    {
        TimeAxis axis;

        axis.setSpan(1);
        QCOMPARE(axis.span(), TimeAxis::kMinSpan);
        axis.setSpan(TimeAxis::kMaxSpan * 2);
        QCOMPARE(axis.span(), TimeAxis::kMaxSpan);
    }

    void floorToNegative()
    {
        QCOMPARE(TimeAxis::floorTo(25, 10), TimeUs(20));
        QCOMPARE(TimeAxis::floorTo(20, 10), TimeUs(20));
        QCOMPARE(TimeAxis::floorTo(-1, 10), TimeUs(-10));
        QCOMPARE(TimeAxis::floorTo(-10, 10), TimeUs(-10));
    }

    void xTimeRoundTrip()
    {
        /* 1000 пикселей на 10 с: 10 мс на пиксель. */
        const TimeAxis axis = axisOf(5 * kSec, 10 * kSec);
        const QRect plot(100, 0, 1000, 50);

        QCOMPARE(axis.xToTime(100, plot), 5 * kSec);
        QCOMPARE(axis.xToTime(1100, plot), 15 * kSec);
        QCOMPARE(axis.xToTime(350, plot), 7500 * kMs);
        QCOMPARE(axis.timeToX(7500 * kMs, plot), 350.0);
        QCOMPARE(axis.usPerPixel(plot.width()), 10 * kMs);
        QCOMPARE(axis.pixelsToTime(-3, plot.width()), -30 * kMs);

        for (int x = plot.left(); x <= plot.right(); x += 37) {
            QCOMPARE(axis.timeToX(axis.xToTime(x, plot), plot), double(x));
        }

        /* Далеко за краями - прижато к краю с запасом. */
        QCOMPARE(axis.timeToX(-1000 * kSec, plot), plot.left() - 16.0);
        QCOMPARE(axis.timeToX(1000 * kSec, plot), plot.right() + 16.0);

        /* Длительность пикселя не меньше микросекунды. */
        QCOMPARE(axisOf(0, 100).usPerPixel(1000), TimeUs(1));
    }

    void zoomAroundKeepsAnchor()
    {
        const QRect plot(0, 0, 1000, 50);
        TimeAxis axis = axisOf(0, 10 * kSec);
        const TimeUs anchor = 2500 * kMs;
        const double before = axis.timeToX(anchor, plot);

        axis.zoomAround(anchor, 0.5);
        QCOMPARE(axis.span(), 5 * kSec);
        QCOMPARE(axis.start(), 1250 * kMs);
        QCOMPARE(axis.timeToX(anchor, plot), before);

        axis.zoomAround(anchor, 4.0);
        QCOMPARE(axis.span(), 20 * kSec);
        QCOMPARE(axis.timeToX(anchor, plot), before);

        /* Пределы ширины те же, что у setSpan. */
        axis.zoomAround(anchor, 1e-9);
        QCOMPARE(axis.span(), TimeAxis::kMinSpan);
    }

    void followToQuantizes()
    {
        TimeAxis axis = axisOf(0, 2 * kSec);

        /* Пиксель - 2 мс: начало окна кратно ему. */
        axis.followTo(5 * kSec + 1, 1000, true);
        QCOMPARE(axis.start(), 3 * kSec);

        /* Часы стоят: правый край ровно на моменте. */
        axis.followTo(5 * kSec + 1, 1000, false);
        QCOMPARE(axis.start(), 3 * kSec + 1);

        /* Левее нуля окно не уходит. */
        axis.followTo(kSec, 1000, true);
        QCOMPARE(axis.start(), TimeUs(0));
    }

    void majorTicksOnRoundValues()
    {
        const LabelClock clock;
        const QFont font;
        TimeAxis axis = axisOf(0, 10 * kSec);

        /* 10 с на 1000 пикселей, подписи не чаще 110 пикселей: шаг 2 с. */
        RulerScale scale = axis.rulerScale(1000, clock, font);

        QVERIFY(scale.valid);
        QCOMPARE(scale.offset, TimeUs(0));
        QCOMPARE(scale.ticks.majorStep, 2 * kSec);
        QCOMPARE(axis.majorTicks(scale), QVector<TimeUs>({0, 2 * kSec, 4 * kSec, 6 * kSec, 8 * kSec, 10 * kSec}));
        QCOMPARE(axis.majorTickLabels(scale, clock), QStringList({"0", "2", "4", "6", "8", "10"}));
        QCOMPARE(axis.scaleText(scale), QString("2 с/дел · окно 10 с"));

        /* Окно не с круглого места: деления всё равно на круглых значениях и только внутри окна. */
        axis.setStart(1500 * kMs);
        scale = axis.rulerScale(1000, clock, font);
        QCOMPARE(axis.majorTicks(scale), QVector<TimeUs>({2 * kSec, 4 * kSec, 6 * kSec, 8 * kSec, 10 * kSec}));

        /* Графика нет: делений нет, в масштабе только ширина окна. */
        scale = axis.rulerScale(0, clock, font);
        QVERIFY(!scale.valid);
        QVERIFY(axis.majorTicks(scale).isEmpty());
        QCOMPARE(axis.scaleText(scale), QString("окно 10 с"));

        QCOMPARE(axisOf(0, 1500 * kMs).scaleText(axisOf(0, 1500 * kMs).rulerScale(1000, clock, font)),
                 QString("200 мс/дел · окно 1.5 с"));
    }

    void wallClockLabelsAcrossMidnight()
    {
        const QFont font;
        const LabelClock clock = wallClockAt(QDate(2026, 7, 15), QTime(23, 59, 0));

        QVERIFY(clock.active());
        QCOMPARE(clock.offset(), (TimeUs(23) * 3600 + 59 * 60) * kSec);
        QCOMPARE(clock.date(0), QString("15.07"));
        QCOMPARE(clock.date(61 * kSec), QString("16.07"));

        /* Окно 2 мин с начала захвата: полночь через минуту. */
        const TimeAxis axis = axisOf(0, 120 * kSec);
        const RulerScale scale = axis.rulerScale(1000, clock, font);
        const QVector<TimeUs> ticks = axis.majorTicks(scale);
        const QStringList labels = axis.majorTickLabels(scale, clock);

        QVERIFY(scale.valid);
        QCOMPARE(scale.offset, clock.offset());
        QCOMPARE(labels.size(), ticks.size());
        QVERIFY(ticks.contains(0));
        QVERIFY(ticks.contains(60 * kSec));

        /* Деления на круглых значениях времени суток, полночь подписана датой. */
        QCOMPARE(labels[ticks.indexOf(0)], QString("23:59:00"));
        QCOMPARE(labels[ticks.indexOf(60 * kSec)], QString("16.07"));
        QCOMPARE(labels.last(), QString("00:01:00"));

        QVERIFY(axis.crossesMidnight(clock, 10 * kSec));
        QCOMPARE(axis.statusTime(30 * kSec, kSec, clock, 10 * kSec), QString("15.07 23:59:30"));

        /* Окно и захват до полуночи: дата в статусе не нужна. */
        const TimeAxis before = axisOf(0, 30 * kSec);

        QVERIFY(!before.crossesMidnight(clock, 10 * kSec));
        QCOMPARE(before.statusTime(30 * kSec, kSec, clock, 10 * kSec), QString("23:59:30"));
        QCOMPARE(before.statusTime(30 * kSec, kMs, clock, 10 * kSec), QString("23:59:30.000"));

        /* Окно до полуночи, но захват уже перешёл её: дата нужна. */
        QVERIFY(before.crossesMidnight(clock, 90 * kSec));
    }

    void wallClockUnknownFallsBack()
    {
        LabelClock clock;

        /* Реальное время выбрано, но начало захвата по часам ПК неизвестно: подписи от начала захвата. */
        clock.wall = true;
        QVERIFY(!clock.active());
        QCOMPARE(clock.offset(), TimeUs(0));

        const TimeAxis axis = axisOf(0, 10 * kSec);
        const RulerScale scale = axis.rulerScale(1000, clock, QFont());

        QCOMPARE(axis.majorTickLabels(scale, clock).first(), QString("0"));
        QCOMPARE(axis.statusTime(1500 * kMs, kMs, clock, 0), QString("1.500"));
        QCOMPARE(TimeAxis::tickLabel(2 * kSec, 2 * kSec, clock), QString("2"));
    }
};

QTEST_MAIN(TestTimeAxis)
#include "tst_timeaxis.moc"
