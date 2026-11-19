#include "unimon/core/timeformat.h"

#include <QtTest>

#include <limits>

using um::AxisTicks;
using um::TimeUs;

namespace {

constexpr TimeUs kMs = 1000;
constexpr TimeUs kSec = 1000 * kMs;
constexpr TimeUs kMin = 60 * kSec;
constexpr TimeUs kHour = 60 * kMin;
constexpr TimeUs kDay = 24 * kHour;

constexpr TimeUs kMaxTime = std::numeric_limits<TimeUs>::max();
constexpr TimeUs kMinTime = std::numeric_limits<TimeUs>::min();
constexpr int kMaxInt = std::numeric_limits<int>::max();

/* Самый крупный шаг ряда, который помещается в TimeUs: 10^8 суток. */
constexpr TimeUs kLargestStep = 100000000 * kDay;

struct Step {
    TimeUs major;
    TimeUs minor;
};

/*
 * Эталонный ряд шагов с мелкими шагами, выписан руками по правилам из
 * timeformat.h. Реализация строит ряд сама, сверяем её с этим списком.
 */
const Step kSeries[] = {
    {1, 1},
    {2, 1},
    {5, 1},
    {10, 2},
    {20, 5},
    {50, 10},
    {100, 20},
    {200, 50},
    {500, 100},
    {1 * kMs, 200},
    {2 * kMs, 500},
    {5 * kMs, 1 * kMs},
    {10 * kMs, 2 * kMs},
    {20 * kMs, 5 * kMs},
    {50 * kMs, 10 * kMs},
    {100 * kMs, 20 * kMs},
    {200 * kMs, 50 * kMs},
    {500 * kMs, 100 * kMs},
    {1 * kSec, 200 * kMs},
    {2 * kSec, 500 * kMs},
    {5 * kSec, 1 * kSec},
    {10 * kSec, 2 * kSec},
    {20 * kSec, 5 * kSec},
    {30 * kSec, 10 * kSec}, // вместо 50 с: минута на 50 с не делится
    {1 * kMin, 10 * kSec}, // исключение из правила "ближайший делитель из ряда" (тот дал бы 20 с)
    {2 * kMin, 1 * kMin},
    {5 * kMin, 1 * kMin},
    {10 * kMin, 5 * kMin},
    {15 * kMin, 5 * kMin},
    {30 * kMin, 15 * kMin},
    {1 * kHour, 30 * kMin},
    {2 * kHour, 1 * kHour},
    {6 * kHour, 2 * kHour},
    {12 * kHour, 6 * kHour},
    {1 * kDay, 12 * kHour},
    {2 * kDay, 1 * kDay},
    {5 * kDay, 1 * kDay},
    {10 * kDay, 5 * kDay},
    {20 * kDay, 10 * kDay},
    {50 * kDay, 10 * kDay},
    {100 * kDay, 50 * kDay},
    {200 * kDay, 100 * kDay},
    {500 * kDay, 100 * kDay},
    {1000 * kDay, 500 * kDay},
};

constexpr int kSeriesSize = static_cast<int>(sizeof(kSeries) / sizeof(kSeries[0]));

/* Номер шага в эталонном ряду или -1. */
int seriesIndex(const TimeUs major)
{
    for (int i = 0; i < kSeriesSize; i++) {
        if (kSeries[i].major == major) {
            return i;
        }
    }

    return -1;
}

/* Имя строки данных: шаг в самых крупных единицах, в которых он целый. */
QByteArray stepName(const TimeUs step)
{
    if (step % kDay == 0) {
        return QByteArray::number(step / kDay) + "d";
    }

    if (step % kHour == 0) {
        return QByteArray::number(step / kHour) + "h";
    }

    if (step % kMin == 0) {
        return QByteArray::number(step / kMin) + "min";
    }

    if (step % kSec == 0) {
        return QByteArray::number(step / kSec) + "s";
    }

    if (step % kMs == 0) {
        return QByteArray::number(step / kMs) + "ms";
    }

    return QByteArray::number(step) + "us";
}

/* Что именно проверялось: для сообщений из тестов с перебором. */
QByteArray describe(const TimeUs visible, const int widthPx, const int minLabelPx, const AxisTicks &ticks)
{
    return "visible=" + QByteArray::number(visible) + " widthPx=" + QByteArray::number(widthPx)
           + " minLabelPx=" + QByteArray::number(minLabelPx) + " major=" + QByteArray::number(ticks.majorStep)
           + " minor=" + QByteArray::number(ticks.minorStep);
}

} // namespace

class TestTimeFormat : public QObject
{
    Q_OBJECT

private slots:
    /* ---- chooseTicks ---- */

    void seriesStepsAndMinorSteps_data()
    {
        QTest::addColumn<TimeUs>("major");
        QTest::addColumn<TimeUs>("minor");

        for (const Step &step : kSeries) {
            QTest::newRow(stepName(step.major).constData()) << step.major << step.minor;
        }
    }

    /* Каждый шаг ряда выбирается, когда нужен ровно он, и получает свой мелкий шаг. */
    void seriesStepsAndMinorSteps()
    {
        QFETCH(TimeUs, major);
        QFETCH(TimeUs, minor);

        /* Пиксель на микросекунду шага: подписи ровно через minLabelPx. */
        const AxisTicks ticks = um::chooseTicks(major, 100, 100);

        QCOMPARE(ticks.majorStep, major);
        QCOMPARE(ticks.minorStep, minor);

        QVERIFY(ticks.minorStep >= 1);
        QVERIFY(ticks.minorStep <= ticks.majorStep);
        QCOMPARE(ticks.majorStep % ticks.minorStep, TimeUs(0));
    }

    void stepSwitchesExactlyAtBoundary_data()
    {
        QTest::addColumn<TimeUs>("step");
        QTest::addColumn<TimeUs>("next");

        for (int i = 0; i + 1 < kSeriesSize; i++) {
            QTest::newRow(stepName(kSeries[i].major).constData()) << kSeries[i].major << kSeries[i + 1].major;
        }
    }

    /* Условие нестрогое: шаг годится, пока подписи не ближе minLabelPx, и сменяется сразу за границей. */
    void stepSwitchesExactlyAtBoundary()
    {
        QFETCH(TimeUs, step);
        QFETCH(TimeUs, next);

        /* 1000 px и 100 px на подпись: на экране ровно десять шагов. */
        QCOMPARE(um::chooseTicks(10 * step, 1000, 100).majorStep, step);
        QCOMPARE(um::chooseTicks(10 * step + 1, 1000, 100).majorStep, next);

        /* Шаг чуть крупнее предыдущего в ряду - всё ещё этот. */
        if (step > 1) {
            QCOMPARE(um::chooseTicks(10 * step - 1, 1000, 100).majorStep, step);
        }
    }

    void typicalScales_data()
    {
        QTest::addColumn<TimeUs>("visible");
        QTest::addColumn<int>("widthPx");
        QTest::addColumn<int>("minLabelPx");
        QTest::addColumn<TimeUs>("major");
        QTest::addColumn<TimeUs>("minor");

        QTest::newRow("5us") << TimeUs(5) << 1000 << 100 << TimeUs(1) << TimeUs(1);
        QTest::newRow("20us") << TimeUs(20) << 1000 << 100 << TimeUs(2) << TimeUs(1);
        QTest::newRow("50us") << TimeUs(50) << 1000 << 100 << TimeUs(5) << TimeUs(1);
        QTest::newRow("100us") << TimeUs(100) << 1000 << 100 << TimeUs(10) << TimeUs(2);
        QTest::newRow("1ms") << 1 * kMs << 1000 << 100 << TimeUs(100) << TimeUs(20);
        QTest::newRow("1.01ms") << TimeUs(1010) << 1000 << 100 << TimeUs(200) << TimeUs(50);
        QTest::newRow("20ms") << 20 * kMs << 1000 << 100 << 2 * kMs << TimeUs(500);
        QTest::newRow("1s/80px") << 1 * kSec << 1000 << 80 << 100 * kMs << 20 * kMs;
        QTest::newRow("10s/800px") << 10 * kSec << 800 << 100 << 2 * kSec << 500 * kMs;
        QTest::newRow("1min") << 1 * kMin << 600 << 100 << 10 * kSec << 2 * kSec;
        QTest::newRow("5min") << 5 * kMin << 600 << 100 << 1 * kMin << 10 * kSec;
        QTest::newRow("2.5min") << 150 * kSec << 600 << 100 << 30 * kSec << 10 * kSec;
        QTest::newRow("5min/101px") << 5 * kMin << 600 << 101 << 1 * kMin << 10 * kSec;
        QTest::newRow("20min") << 20 * kMin << 1000 << 100 << 2 * kMin << 1 * kMin;
        QTest::newRow("1h/1200px") << 1 * kHour << 1200 << 100 << 5 * kMin << 1 * kMin;
        QTest::newRow("1h") << 1 * kHour << 1000 << 100 << 10 * kMin << 5 * kMin;
        QTest::newRow("2.5h") << 150 * kMin << 1000 << 100 << 15 * kMin << 5 * kMin;
        QTest::newRow("3h") << 3 * kHour << 1000 << 100 << 30 * kMin << 15 * kMin;
        QTest::newRow("6h") << 6 * kHour << 1000 << 100 << 1 * kHour << 30 * kMin;
        QTest::newRow("12h") << 12 * kHour << 1000 << 100 << 2 * kHour << 1 * kHour;
        QTest::newRow("2d") << 2 * kDay << 1000 << 100 << 6 * kHour << 2 * kHour;
        QTest::newRow("4d") << 4 * kDay << 1000 << 100 << 12 * kHour << 6 * kHour;
        QTest::newRow("7d") << 7 * kDay << 1000 << 100 << 1 * kDay << 12 * kHour;
        QTest::newRow("15d") << 15 * kDay << 1000 << 100 << 2 * kDay << 1 * kDay;
        QTest::newRow("30d") << 30 * kDay << 1000 << 100 << 5 * kDay << 1 * kDay;
        QTest::newRow("70d") << 70 * kDay << 1000 << 100 << 10 * kDay << 5 * kDay;
        QTest::newRow("150d") << 150 * kDay << 1000 << 100 << 20 * kDay << 10 * kDay;
        QTest::newRow("300d") << 300 * kDay << 1000 << 100 << 50 * kDay << 10 * kDay;

        /* Подпись шире всей шкалы - не ошибка, просто шаг больше видимого отрезка. */
        QTest::newRow("label wider than axis") << 1 * kSec << 100 << 1000 << 10 * kSec << 2 * kSec;
    }

    void typicalScales()
    {
        QFETCH(TimeUs, visible);
        QFETCH(int, widthPx);
        QFETCH(int, minLabelPx);
        QFETCH(TimeUs, major);
        QFETCH(TimeUs, minor);

        const AxisTicks ticks = um::chooseTicks(visible, widthPx, minLabelPx);

        QCOMPARE(ticks.majorStep, major);
        QCOMPARE(ticks.minorStep, minor);
    }

    /*
     * Перебор масштабов от микросекунд до сотен суток: выбранный шаг держит
     * подписи не ближе minLabelPx, а предыдущий шаг ряда - уже нет.
     */
    void labelSpacingHoldsOnAllScales()
    {
        const int widths[] = {100, 137, 800, 1920, 3840};
        const int minLabels[] = {1, 60, 100, 200};
        int checked = 0;

        for (TimeUs visible = 1; visible <= 500 * kDay; visible = visible * 137 / 100 + 1) {
            for (const int widthPx : widths) {
                for (const int minLabelPx : minLabels) {
                    const AxisTicks ticks = um::chooseTicks(visible, widthPx, minLabelPx);
                    const QByteArray what = describe(visible, widthPx, minLabelPx, ticks);
                    const int index = seriesIndex(ticks.majorStep);

                    QVERIFY2(index >= 0, what.constData());

                    /*
                     * majorStep * widthPx / visible >= minLabelPx, пересчитанное
                     * в целых без переполнения: шаг не меньше
                     * ceil(visible * minLabelPx / widthPx).
                     */
                    const TimeUs required = (visible * minLabelPx + widthPx - 1) / widthPx;

                    QVERIFY2(ticks.majorStep >= required, what.constData());

                    if (index > 0) {
                        QVERIFY2(kSeries[index - 1].major < required, what.constData());
                    }

                    QVERIFY2(ticks.minorStep == kSeries[index].minor, what.constData());
                    QVERIFY2(ticks.minorStep >= 1, what.constData());
                    QVERIFY2(ticks.majorStep % ticks.minorStep == 0, what.constData());
                    checked++;
                }
            }
        }

        QVERIFY(checked > 1000);
    }

    void degenerateInputs_data()
    {
        QTest::addColumn<TimeUs>("visible");
        QTest::addColumn<int>("widthPx");
        QTest::addColumn<int>("minLabelPx");
        QTest::addColumn<TimeUs>("major");
        QTest::addColumn<TimeUs>("minor");

        QTest::newRow("zero visible") << TimeUs(0) << 1000 << 100 << TimeUs(1) << TimeUs(1);
        QTest::newRow("negative visible") << -5 * kSec << 1000 << 100 << TimeUs(1) << TimeUs(1);
        QTest::newRow("lowest visible") << kMinTime << 1000 << 100 << TimeUs(1) << TimeUs(1);
        QTest::newRow("zero width") << 1 * kSec << 0 << 100 << TimeUs(1) << TimeUs(1);
        QTest::newRow("negative width") << 1 * kSec << -1 << 100 << TimeUs(1) << TimeUs(1);
        QTest::newRow("all zero") << TimeUs(0) << 0 << 0 << TimeUs(1) << TimeUs(1);

        /* Заголовок про minLabelPx <= 0 молчит: ограничения нет, годится самый мелкий шаг. */
        QTest::newRow("zero label") << 1 * kSec << 1000 << 0 << TimeUs(1) << TimeUs(1);
        QTest::newRow("negative label") << 1 * kSec << 1000 << -10 << TimeUs(1) << TimeUs(1);

        /* Шаг мельче 1 мкс не бывает, как бы ни растянули шкалу. */
        QTest::newRow("1us over 1000px") << TimeUs(1) << 1000 << 100 << TimeUs(1) << TimeUs(1);
        QTest::newRow("1us over max width") << TimeUs(1) << kMaxInt << 1 << TimeUs(1) << TimeUs(1);

        /* Большие числа, при которых visible * minLabelPx в qint64 уже не помещается. */
        QTest::newRow("max visible, max width") << kMaxTime << kMaxInt << 1 << 2 * kHour << 1 * kHour;
        QTest::newRow("max width, max label") << 10 * kSec << kMaxInt << kMaxInt << 10 * kSec << 2 * kSec;
        QTest::newRow("30d, max label") << 30 * kDay << 1000 << kMaxInt << kLargestStep << kLargestStep / 2;

        /* Нужный шаг больше любого представимого: остаётся самый крупный шаг ряда. */
        QTest::newRow("largest step exactly") << kLargestStep << 1 << 1 << kLargestStep << kLargestStep / 2;
        QTest::newRow("beyond largest step") << kLargestStep + 1 << 1 << 1 << kLargestStep << kLargestStep / 2;
        QTest::newRow("max visible") << kMaxTime << 1 << 1 << kLargestStep << kLargestStep / 2;
        QTest::newRow("max everything") << kMaxTime << 1 << kMaxInt << kLargestStep << kLargestStep / 2;
    }

    void degenerateInputs()
    {
        QFETCH(TimeUs, visible);
        QFETCH(int, widthPx);
        QFETCH(int, minLabelPx);
        QFETCH(TimeUs, major);
        QFETCH(TimeUs, minor);

        const AxisTicks ticks = um::chooseTicks(visible, widthPx, minLabelPx);

        QCOMPARE(ticks.majorStep, major);
        QCOMPARE(ticks.minorStep, minor);
        QCOMPARE(ticks.majorStep % ticks.minorStep, TimeUs(0));
    }

    /* ---- formatAxisTime ---- */

    void axisTimeForms_data()
    {
        QTest::addColumn<TimeUs>("t");
        QTest::addColumn<TimeUs>("majorStep");
        QTest::addColumn<QString>("text");

        /* Примеры из постановки. */
        QTest::newRow("seconds, ms step") << TimeUs(12345000) << 1 * kMs << QStringLiteral("12.345");
        QTest::newRow("negative fraction") << TimeUs(-500000) << 100 * kMs << QStringLiteral("-0.5");
        QTest::newRow("whole seconds") << 7 * kSec << 1 * kSec << QStringLiteral("7");
        QTest::newRow("minutes with fraction") << TimeUs(62500000) << 500 * kMs << QStringLiteral("1:02.5");
        QTest::newRow("hours") << 3723 * kSec << 1 * kSec << QStringLiteral("1:02:03");
        QTest::newRow("zero") << TimeUs(0) << 1 * kSec << QStringLiteral("0");
        QTest::newRow("negative minutes") << -62 * kSec << 1 * kSec << QStringLiteral("-1:02");

        /* Границы форм записи. */
        QTest::newRow("59s") << 59 * kSec << 1 * kSec << QStringLiteral("59");
        QTest::newRow("60s") << 60 * kSec << 1 * kSec << QStringLiteral("1:00");
        QTest::newRow("59.999s") << TimeUs(59999000) << 1 * kMs << QStringLiteral("59.999");
        QTest::newRow("60.000s") << 60 * kSec << 1 * kMs << QStringLiteral("1:00.000");
        QTest::newRow("10:05") << 605 * kSec << 5 * kSec << QStringLiteral("10:05");
        QTest::newRow("59:59") << 3599 * kSec << 1 * kSec << QStringLiteral("59:59");
        QTest::newRow("1:00:00") << 1 * kHour << 1 * kSec << QStringLiteral("1:00:00");
        QTest::newRow("59:59.9") << TimeUs(3599900000) << 100 * kMs << QStringLiteral("59:59.9");
        QTest::newRow("1:00:00.0") << 1 * kHour << 100 * kMs << QStringLiteral("1:00:00.0");
        QTest::newRow("hours with fraction") << TimeUs(3723400000) << 200 * kMs << QStringLiteral("1:02:03.4");
        QTest::newRow("hours with us") << TimeUs(3723000004) << TimeUs(2) << QStringLiteral("1:02:03.000004");

        /* Сутки отдельно не пишутся: часы идут дальше 24. */
        QTest::newRow("25h") << 25 * kHour + 5 * kSec << 1 * kHour << QStringLiteral("25:00:05");
        QTest::newRow("100h") << 100 * kHour << 1 * kDay << QStringLiteral("100:00:00");
        QTest::newRow("300d") << 300 * kDay << 50 * kDay << QStringLiteral("7200:00:00");

        /* Минус один раз в начале в любой форме. */
        QTest::newRow("negative seconds") << TimeUs(-12345000) << 1 * kMs << QStringLiteral("-12.345");
        QTest::newRow("negative us") << TimeUs(-1) << TimeUs(1) << QStringLiteral("-0.000001");
        QTest::newRow("negative minutes with fraction") << TimeUs(-62500000) << 500 * kMs << QStringLiteral("-1:02.5");
        QTest::newRow("negative hours") << -3723 * kSec << 1 * kSec << QStringLiteral("-1:02:03");
        QTest::newRow("negative hours with fraction") << TimeUs(-3723400000) << 100 * kMs
                                                      << QStringLiteral("-1:02:03.4");
    }

    void axisTimeForms()
    {
        QFETCH(TimeUs, t);
        QFETCH(TimeUs, majorStep);
        QFETCH(QString, text);

        QCOMPARE(um::formatAxisTime(t, majorStep), text);
    }

    void axisTimeDecimals_data()
    {
        QTest::addColumn<TimeUs>("majorStep");
        QTest::addColumn<QString>("text");

        /* Одно и то же время 1.234567 с при разных шагах шкалы. */
        QTest::newRow("1us") << TimeUs(1) << QStringLiteral("1.234567");
        QTest::newRow("2us") << TimeUs(2) << QStringLiteral("1.234567");
        QTest::newRow("5us") << TimeUs(5) << QStringLiteral("1.234567");
        QTest::newRow("10us") << TimeUs(10) << QStringLiteral("1.23457");
        QTest::newRow("50us") << TimeUs(50) << QStringLiteral("1.23457");
        QTest::newRow("100us") << TimeUs(100) << QStringLiteral("1.2346");
        QTest::newRow("200us") << TimeUs(200) << QStringLiteral("1.2346");
        QTest::newRow("1ms") << 1 * kMs << QStringLiteral("1.235");
        QTest::newRow("5ms") << 5 * kMs << QStringLiteral("1.235");
        QTest::newRow("10ms") << 10 * kMs << QStringLiteral("1.23");
        QTest::newRow("20ms") << 20 * kMs << QStringLiteral("1.23");
        QTest::newRow("100ms") << 100 * kMs << QStringLiteral("1.2");
        QTest::newRow("200ms") << 200 * kMs << QStringLiteral("1.2");
        QTest::newRow("500ms") << 500 * kMs << QStringLiteral("1.2");
        QTest::newRow("1s") << 1 * kSec << QStringLiteral("1");
        QTest::newRow("5s") << 5 * kSec << QStringLiteral("1");
        QTest::newRow("15min") << 15 * kMin << QStringLiteral("1");
        QTest::newRow("1d") << 1 * kDay << QStringLiteral("1");

        /* Шаг не из ряда: знаков столько, сколько нужно самому шагу. */
        QTest::newRow("1.5s") << TimeUs(1500000) << QStringLiteral("1.2");
        QTest::newRow("1.25s") << TimeUs(1250000) << QStringLiteral("1.23");
        QTest::newRow("1.000001s") << TimeUs(1000001) << QStringLiteral("1.234567");

        /* Шаг неизвестен (заголовок про это молчит): время пишется с точностью до микросекунды. */
        QTest::newRow("zero step") << TimeUs(0) << QStringLiteral("1.234567");
        QTest::newRow("negative step") << TimeUs(-1000) << QStringLiteral("1.234567");
    }

    void axisTimeDecimals()
    {
        QFETCH(TimeUs, majorStep);
        QFETCH(QString, text);

        QCOMPARE(um::formatAxisTime(1234567, majorStep), text);
    }

    /* Деления шкалы подряд: нули в дробной части не теряются, соседние подписи различимы. */
    void axisLabelsAlongScale()
    {
        QStringList labels;

        for (TimeUs t = -400 * kMs; t <= 400 * kMs; t += 200 * kMs) {
            labels << um::formatAxisTime(t, 200 * kMs);
        }

        QCOMPARE(labels, QStringList({QStringLiteral("-0.4"), QStringLiteral("-0.2"), QStringLiteral("0.0"),
                                      QStringLiteral("0.2"), QStringLiteral("0.4")}));

        labels.clear();

        for (TimeUs t = 59 * kSec + 990 * kMs; t <= 60 * kSec + 10 * kMs; t += 5 * kMs) {
            labels << um::formatAxisTime(t, 5 * kMs);
        }

        QCOMPARE(labels, QStringList({QStringLiteral("59.990"), QStringLiteral("59.995"), QStringLiteral("1:00.000"),
                                      QStringLiteral("1:00.005"), QStringLiteral("1:00.010")}));
    }

    void axisTimeRounding_data()
    {
        QTest::addColumn<TimeUs>("t");
        QTest::addColumn<TimeUs>("majorStep");
        QTest::addColumn<QString>("text");

        /* t не кратно шагу: округление к ближайшему, половина - от нуля. */
        QTest::newRow("down") << TimeUs(12345499) << 1 * kMs << QStringLiteral("12.345");
        QTest::newRow("half up") << TimeUs(12345500) << 1 * kMs << QStringLiteral("12.346");
        QTest::newRow("up") << TimeUs(12345678) << 1 * kMs << QStringLiteral("12.346");
        QTest::newRow("negative down") << TimeUs(-12345499) << 1 * kMs << QStringLiteral("-12.345");
        QTest::newRow("negative half") << TimeUs(-12345500) << 1 * kMs << QStringLiteral("-12.346");
        QTest::newRow("half second") << TimeUs(500000) << 1 * kSec << QStringLiteral("1");
        QTest::newRow("negative half second") << TimeUs(-500000) << 1 * kSec << QStringLiteral("-1");
        QTest::newRow("below half second") << TimeUs(499999) << 1 * kSec << QStringLiteral("0");

        /* Округлилось до нуля - минуса нет. */
        QTest::newRow("negative to zero") << TimeUs(-499999) << 1 * kSec << QStringLiteral("0");
        QTest::newRow("negative to zero, fraction") << TimeUs(-40000) << 100 * kMs << QStringLiteral("0.0");
        QTest::newRow("zero with fraction") << TimeUs(0) << 1 * kMs << QStringLiteral("0.000");

        /* Округление переводит в следующую форму записи, а не даёт "60" секунд или минут. */
        QTest::newRow("59.9996 to 1:00.000") << TimeUs(59999600) << 1 * kMs << QStringLiteral("1:00.000");
        QTest::newRow("59.9994 stays") << TimeUs(59999400) << 1 * kMs << QStringLiteral("59.999");
        QTest::newRow("59.6 to 1:00") << TimeUs(59600000) << 1 * kSec << QStringLiteral("1:00");
        QTest::newRow("59.4 stays") << TimeUs(59400000) << 1 * kSec << QStringLiteral("59");
        QTest::newRow("119.96 to 2:00.0") << TimeUs(119960000) << 100 * kMs << QStringLiteral("2:00.0");
        QTest::newRow("3599.96 to 1:00:00.0") << TimeUs(3599960000) << 100 * kMs << QStringLiteral("1:00:00.0");
        QTest::newRow("3599.6 to 1:00:00") << TimeUs(3599600000) << 1 * kSec << QStringLiteral("1:00:00");
        QTest::newRow("7199.5 to 2:00:00") << TimeUs(7199500000) << 1 * kSec << QStringLiteral("2:00:00");
        QTest::newRow("negative 59.6 to -1:00") << TimeUs(-59600000) << 1 * kSec << QStringLiteral("-1:00");
    }

    void axisTimeRounding()
    {
        QFETCH(TimeUs, t);
        QFETCH(TimeUs, majorStep);
        QFETCH(QString, text);

        QCOMPARE(um::formatAxisTime(t, majorStep), text);
    }

    /* ---- formatClockTime ---- */

    /* Одно и то же время 14:32:05.120350 при разных шагах шкалы: знаков столько, сколько нужно шагу. */
    void clockTimeDecimals_data()
    {
        QTest::addColumn<TimeUs>("majorStep");
        QTest::addColumn<QString>("text");

        const QString base = QStringLiteral("14:32:05");

        QTest::newRow("1s") << 1 * kSec << base;
        QTest::newRow("2s") << 2 * kSec << base;
        QTest::newRow("5s") << 5 * kSec << base;
        QTest::newRow("500ms") << 500 * kMs << base + QStringLiteral(".1");
        QTest::newRow("200ms") << 200 * kMs << base + QStringLiteral(".1");
        QTest::newRow("100ms") << 100 * kMs << base + QStringLiteral(".1");
        QTest::newRow("50ms") << 50 * kMs << base + QStringLiteral(".12");
        QTest::newRow("20ms") << 20 * kMs << base + QStringLiteral(".12");
        QTest::newRow("10ms") << 10 * kMs << base + QStringLiteral(".12");
        QTest::newRow("5ms") << 5 * kMs << base + QStringLiteral(".120");
        QTest::newRow("2ms") << 2 * kMs << base + QStringLiteral(".120");
        QTest::newRow("1ms") << 1 * kMs << base + QStringLiteral(".120");
        QTest::newRow("500us") << TimeUs(500) << base + QStringLiteral(".1203");
        QTest::newRow("200us") << TimeUs(200) << base + QStringLiteral(".1203");
        QTest::newRow("100us") << TimeUs(100) << base + QStringLiteral(".1203");
        QTest::newRow("50us") << TimeUs(50) << base + QStringLiteral(".12035");
        QTest::newRow("20us") << TimeUs(20) << base + QStringLiteral(".12035");
        QTest::newRow("10us") << TimeUs(10) << base + QStringLiteral(".12035");
        QTest::newRow("5us") << TimeUs(5) << base + QStringLiteral(".120350");
        QTest::newRow("2us") << TimeUs(2) << base + QStringLiteral(".120350");
        QTest::newRow("1us") << TimeUs(1) << base + QStringLiteral(".120350");

        /* Шаг неизвестен: как и в formatAxisTime, пишется с точностью до микросекунды. */
        QTest::newRow("zero step") << TimeUs(0) << base + QStringLiteral(".120350");
        QTest::newRow("negative step") << TimeUs(-1000) << base + QStringLiteral(".120350");
    }

    void clockTimeDecimals()
    {
        QFETCH(TimeUs, majorStep);
        QFETCH(QString, text);

        const TimeUs t = 52325 * kSec + 120350;

        QCOMPARE(um::formatClockTime(t, majorStep), text);
    }

    void clockTimeEdges_data()
    {
        QTest::addColumn<TimeUs>("sinceMidnight");
        QTest::addColumn<TimeUs>("majorStep");
        QTest::addColumn<QString>("text");

        /* Полночь и последняя микросекунда суток. */
        QTest::newRow("midnight") << TimeUs(0) << 1 * kSec << QStringLiteral("00:00:00");
        QTest::newRow("midnight, us") << TimeUs(0) << TimeUs(1) << QStringLiteral("00:00:00.000000");
        QTest::newRow("last us") << kDay - 1 << TimeUs(1) << QStringLiteral("23:59:59.999999");
        QTest::newRow("last us, 1s") << kDay - 1 << 1 * kSec << QStringLiteral("23:59:59");

        /* Значение больше суток: часы идут дальше, сутки отбрасываются. */
        QTest::newRow("25h1m2s") << 25 * kHour + 1 * kMin + 2 * kSec << 1 * kSec << QStringLiteral("01:01:02");
        QTest::newRow("3 days + 14:32:05") << 3 * kDay + 52325 * kSec << 1 * kSec << QStringLiteral("14:32:05");

        /* Отрицательное приводится в те же сутки. */
        QTest::newRow("-1s") << -1 * kSec << 1 * kSec << QStringLiteral("23:59:59");
        QTest::newRow("-1us") << TimeUs(-1) << TimeUs(1) << QStringLiteral("23:59:59.999999");
        QTest::newRow("-1us, 1s") << TimeUs(-1) << 1 * kSec << QStringLiteral("23:59:59");
        QTest::newRow("-1 day") << -kDay << 1 * kSec << QStringLiteral("00:00:00");
        QTest::newRow("-1 day - 1s") << -kDay - 1 * kSec << 1 * kSec << QStringLiteral("23:59:59");

        /* Усечение, а не округление: 14:32:05.999999 не становится 14:32:06. */
        QTest::newRow("truncate 1s") << TimeUs(52325999999) << 1 * kSec << QStringLiteral("14:32:05");
        QTest::newRow("truncate 100ms") << TimeUs(52325999999) << 100 * kMs << QStringLiteral("14:32:05.9");
    }

    void clockTimeEdges()
    {
        QFETCH(TimeUs, sinceMidnight);
        QFETCH(TimeUs, majorStep);
        QFETCH(QString, text);

        QCOMPARE(um::formatClockTime(sinceMidnight, majorStep), text);
    }

    /* ---- formatDuration ---- */

    void duration_data()
    {
        QTest::addColumn<TimeUs>("duration");
        QTest::addColumn<QString>("text");

        QTest::newRow("zero") << TimeUs(0) << QStringLiteral("0 с");

        /* Меньше миллисекунды - целые микросекунды. */
        QTest::newRow("1us") << TimeUs(1) << QStringLiteral("1 мкс");
        QTest::newRow("7us") << TimeUs(7) << QStringLiteral("7 мкс");
        QTest::newRow("85us") << TimeUs(85) << QStringLiteral("85 мкс");
        QTest::newRow("850us") << TimeUs(850) << QStringLiteral("850 мкс");
        QTest::newRow("999us") << TimeUs(999) << QStringLiteral("999 мкс");

        /* Миллисекунды: три значащие цифры, хвостовые нули остаются. */
        QTest::newRow("1ms") << TimeUs(1000) << QStringLiteral("1.00 мс");
        QTest::newRow("1.234ms") << TimeUs(1234) << QStringLiteral("1.23 мс");
        QTest::newRow("1.235ms") << TimeUs(1235) << QStringLiteral("1.24 мс");
        QTest::newRow("1.5ms") << TimeUs(1500) << QStringLiteral("1.50 мс");
        QTest::newRow("9.994ms") << TimeUs(9994) << QStringLiteral("9.99 мс");
        QTest::newRow("9.995ms") << TimeUs(9995) << QStringLiteral("10.0 мс");
        QTest::newRow("12.3ms") << TimeUs(12300) << QStringLiteral("12.3 мс");
        QTest::newRow("12.349ms") << TimeUs(12349) << QStringLiteral("12.3 мс");
        QTest::newRow("12.35ms") << TimeUs(12350) << QStringLiteral("12.4 мс");
        QTest::newRow("99.949ms") << TimeUs(99949) << QStringLiteral("99.9 мс");
        QTest::newRow("99.95ms") << TimeUs(99950) << QStringLiteral("100 мс");
        QTest::newRow("120ms") << TimeUs(120000) << QStringLiteral("120 мс");
        QTest::newRow("123.456ms") << TimeUs(123456) << QStringLiteral("123 мс");
        QTest::newRow("999.499ms") << TimeUs(999499) << QStringLiteral("999 мс");

        /* Секунды. 999.5 мс - уже не "1000 мс". */
        QTest::newRow("999.5ms") << TimeUs(999500) << QStringLiteral("1.00 с");
        QTest::newRow("1s") << TimeUs(1000000) << QStringLiteral("1.00 с");
        QTest::newRow("1.23s") << TimeUs(1230000) << QStringLiteral("1.23 с");
        QTest::newRow("1.234999s") << TimeUs(1234999) << QStringLiteral("1.23 с");
        QTest::newRow("1.235s") << TimeUs(1235000) << QStringLiteral("1.24 с");
        QTest::newRow("9.994999s") << TimeUs(9994999) << QStringLiteral("9.99 с");
        QTest::newRow("9.995s") << TimeUs(9995000) << QStringLiteral("10.0 с");
        QTest::newRow("12.3s") << TimeUs(12300000) << QStringLiteral("12.3 с");
        QTest::newRow("59.9s") << TimeUs(59900000) << QStringLiteral("59.9 с");
        QTest::newRow("59.949999s") << TimeUs(59949999) << QStringLiteral("59.9 с");

        /* От минуты - "м:сс.д". 59.95 с - уже не "60.0 с". */
        QTest::newRow("59.95s") << TimeUs(59950000) << QStringLiteral("1:00.0");
        QTest::newRow("59.96s") << TimeUs(59960000) << QStringLiteral("1:00.0");
        QTest::newRow("60s") << TimeUs(60000000) << QStringLiteral("1:00.0");
        QTest::newRow("62.5s") << TimeUs(62500000) << QStringLiteral("1:02.5");
        QTest::newRow("62.549999s") << TimeUs(62549999) << QStringLiteral("1:02.5");
        QTest::newRow("62.55s") << TimeUs(62550000) << QStringLiteral("1:02.6");
        QTest::newRow("119.95s") << TimeUs(119950000) << QStringLiteral("2:00.0");
        QTest::newRow("10min") << 10 * kMin << QStringLiteral("10:00.0");
        QTest::newRow("3599.949999s") << TimeUs(3599949999) << QStringLiteral("59:59.9");

        /* От часа - "ч:мм:сс" без дроби. 3599.95 с - уже не "60:00.0". */
        QTest::newRow("3599.95s") << TimeUs(3599950000) << QStringLiteral("1:00:00");
        QTest::newRow("1h") << 1 * kHour << QStringLiteral("1:00:00");
        QTest::newRow("1:02:03") << 3723 * kSec << QStringLiteral("1:02:03");
        QTest::newRow("1:02:03.499999") << TimeUs(3723499999) << QStringLiteral("1:02:03");
        QTest::newRow("1:02:03.5") << TimeUs(3723500000) << QStringLiteral("1:02:04");
        QTest::newRow("1:59:59.5") << TimeUs(7199500000) << QStringLiteral("2:00:00");
        QTest::newRow("100h") << 100 * kHour << QStringLiteral("100:00:00");
        QTest::newRow("300d") << 300 * kDay + 61 * kSec << QStringLiteral("7200:01:01");

        /* Отрицательные: то же самое с минусом. */
        QTest::newRow("-1us") << TimeUs(-1) << QStringLiteral("-1 мкс");
        QTest::newRow("-850us") << TimeUs(-850) << QStringLiteral("-850 мкс");
        QTest::newRow("-12.3ms") << TimeUs(-12300) << QStringLiteral("-12.3 мс");
        QTest::newRow("-999.5ms") << TimeUs(-999500) << QStringLiteral("-1.00 с");
        QTest::newRow("-1.23s") << TimeUs(-1230000) << QStringLiteral("-1.23 с");
        QTest::newRow("-59.95s") << TimeUs(-59950000) << QStringLiteral("-1:00.0");
        QTest::newRow("-62.5s") << TimeUs(-62500000) << QStringLiteral("-1:02.5");
        QTest::newRow("-1:02:03") << -3723 * kSec << QStringLiteral("-1:02:03");
    }

    void duration()
    {
        QFETCH(TimeUs, duration);
        QFETCH(QString, text);

        QCOMPARE(um::formatDuration(duration), text);
    }

    /* Края диапазона qint64: без переполнения при взятии модуля и округлении. */
    void axisDecimalsFollowsStep()
    {
        QCOMPARE(um::axisDecimals(1 * kSec), 0);
        QCOMPARE(um::axisDecimals(30 * kSec), 0);
        QCOMPARE(um::axisDecimals(1 * kDay), 0);
        QCOMPARE(um::axisDecimals(500 * kMs), 1);
        QCOMPARE(um::axisDecimals(200 * kMs), 1);
        QCOMPARE(um::axisDecimals(50 * kMs), 2);
        QCOMPARE(um::axisDecimals(1 * kMs), 3);
        QCOMPARE(um::axisDecimals(TimeUs(5)), 6);
        QCOMPARE(um::axisDecimals(TimeUs(1)), 6);

        /* Шаг неизвестен: время как есть. */
        QCOMPARE(um::axisDecimals(0), 6);
    }

    void thirtySecondStepReplacesFifty()
    {
        /* 25 с на подпись раньше давали шаг 50 с, теперь 30 с с мелким 10 с. */
        const um::AxisTicks ticks = um::chooseTicks(150 * kSec, 600, 100);

        QCOMPARE(ticks.majorStep, 30 * kSec);
        QCOMPARE(ticks.minorStep, 10 * kSec);

        /* Шаг в 40..60 с - уже минута, а не 50 с. */
        QCOMPARE(um::chooseTicks(240 * kSec, 600, 100).majorStep, 1 * kMin);
    }

    void extremeValues()
    {
        /* 2^63 мкс = 2562047788 ч 00 мин 54.775808 с. */
        QCOMPARE(um::formatAxisTime(kMinTime, 1), QStringLiteral("-2562047788:00:54.775808"));
        QCOMPARE(um::formatAxisTime(kMaxTime, 1), QStringLiteral("2562047788:00:54.775807"));
        QCOMPARE(um::formatAxisTime(kMinTime, kSec), QStringLiteral("-2562047788:00:55"));
        QCOMPARE(um::formatAxisTime(kMaxTime, kDay), QStringLiteral("2562047788:00:55"));

        QCOMPARE(um::formatDuration(kMinTime), QStringLiteral("-2562047788:00:55"));
        QCOMPARE(um::formatDuration(kMaxTime), QStringLiteral("2562047788:00:55"));
    }
};

QTEST_APPLESS_MAIN(TestTimeFormat)
#include "tst_timeformat.moc"
