#include "unimon/core/timeformat.h"

#include <algorithm>
#include <limits>
#include <vector>

namespace um {

namespace {

constexpr TimeUs kMs = 1000;
constexpr TimeUs kSecond = 1000 * kMs;
constexpr TimeUs kMinute = 60 * kSecond;
constexpr TimeUs kHour = 60 * kMinute;
constexpr TimeUs kDay = 24 * kHour;
constexpr TimeUs kMaxTime = std::numeric_limits<TimeUs>::max();

/* Степени десяти: число долей в секунде при записи с n знаками после запятой. */
constexpr quint64 kPow10[] = {1, 10, 100, 1000, 10000, 100000, 1000000};

/*
 * Ряд шагов шкалы по возрастанию: 1, 2, 5 * 10^n мкс до 20 с, 30 с (50 с не
 * берётся: минута на него не делится), затем минуты, часы и сутки. Сутки идут
 * снова рядом 1, 2, 5 * 10^n, пока шаг помещается в TimeUs (последний - 10^8 суток).
 */
std::vector<TimeUs> buildSteps()
{
    std::vector<TimeUs> steps;

    for (TimeUs decade = 1; decade < kMinute; decade *= 10) {
        steps.push_back(decade);
        steps.push_back(2 * decade);

        steps.push_back(decade == 10 * kSecond ? 30 * kSecond : 5 * decade);
    }

    for (const int minutes : {1, 2, 5, 10, 15, 30}) {
        steps.push_back(minutes * kMinute);
    }

    for (const int hours : {1, 2, 6, 12}) {
        steps.push_back(hours * kHour);
    }

    for (TimeUs decade = kDay;; decade *= 10) {
        for (const int lead : {1, 2, 5}) {
            if (decade > kMaxTime / lead) {
                return steps;
            }

            steps.push_back(lead * decade);
        }

        if (decade > kMaxTime / 10) {
            return steps;
        }
    }
}

const std::vector<TimeUs> &stepSeries()
{
    static const std::vector<TimeUs> steps = buildSteps();

    return steps;
}

/*
 * Наименьший шаг в мкс, при котором подписи стоят не ближе minLabelPx:
 * ceil(visible * minLabelPx / widthPx). Все аргументы положительны. Деление
 * идёт раньше умножения, чтобы не переполниться; если результат не помещается
 * в TimeUs, возвращается наибольшее значение TimeUs.
 */
TimeUs requiredStep(const TimeUs visible, const int widthPx, const int minLabelPx)
{
    const TimeUs whole = visible / widthPx;
    const TimeUs rest = visible % widthPx;
    const TimeUs tail = (rest * minLabelPx + widthPx - 1) / widthPx; // не больше minLabelPx

    if (whole > (kMaxTime - tail) / minLabelPx) {
        return kMaxTime;
    }

    return whole * minLabelPx + tail;
}

/* Мелкий шаг для шага ряда с номером index. */
TimeUs minorStepFor(const std::vector<TimeUs> &steps, const size_t index)
{
    const TimeUs major = steps[index];

    if (major == 30 * kSecond) {
        /* Общее правило дало бы 6 с, а минуту привычнее считать десятками секунд. */
        return 10 * kSecond;
    }

    if (major < kMinute) {
        TimeUs lead = major;

        while (lead >= 10) {
            lead /= 10;
        }

        /* 1 и 2 мкс нацело не делятся: мелкий шаг не меньше 1 мкс. */
        return qMax<TimeUs>(1, (lead == 2) ? major / 4 : major / 5);
    }

    if (major == kMinute) {
        /*
         * По общему правилу здесь вышло бы 20 с (три части на минуту). Минуту
         * привычнее делить на шесть частей по 10 с.
         */
        return 10 * kSecond;
    }

    for (size_t i = index; i > 0; i--) {
        if (major % steps[i - 1] == 0) {
            return steps[i - 1];
        }
    }

    return major;
}

/* Модуль значения; годится и для наименьшего TimeUs. */
quint64 magnitude(const TimeUs t)
{
    return (t < 0) ? quint64(0) - static_cast<quint64>(t) : static_cast<quint64>(t);
}

/* Деление с округлением к ближайшему, половина - вверх. */
quint64 roundDiv(const quint64 value, const quint64 unit)
{
    const quint64 rest = value % unit;

    return value / unit + ((rest >= unit - rest) ? 1 : 0);
}

QString twoDigits(const quint64 value)
{
    return QStringLiteral("%1").arg(value, 2, 10, QLatin1Char('0'));
}

/* Число, заданное в долях 10^-decimals: "12.345", при decimals == 0 - "7". */
QString fixedText(const quint64 units, const int decimals)
{
    QString text = QString::number(units / kPow10[decimals]);

    if (decimals > 0) {
        text += QLatin1Char('.');
        text += QStringLiteral("%1").arg(units % kPow10[decimals], decimals, 10, QLatin1Char('0'));
    }

    return text;
}

/*
 * Время без знака, заданное в долях секунды 10^-decimals: секунды, "м:сс" или
 * "ч:мм:сс" с дробью из decimals знаков. Форма выбирается по уже округлённому
 * значению, поэтому "60.0" или "59:60" получиться не может.
 */
QString clockText(const quint64 units, const int decimals)
{
    const quint64 perSecond = kPow10[decimals];
    const quint64 seconds = units / perSecond;

    if (seconds < 60) {
        return fixedText(units, decimals);
    }

    QString text;

    if (seconds < 3600) {
        text = QString::number(seconds / 60);
    } else {
        text = QString::number(seconds / 3600) + QLatin1Char(':') + twoDigits(seconds / 60 % 60);
    }

    text += QLatin1Char(':');
    text += twoDigits(seconds % 60);

    if (decimals > 0) {
        text += QLatin1Char('.');
        text += QStringLiteral("%1").arg(units % perSecond, decimals, 10, QLatin1Char('0'));
    }

    return text;
}

/*
 * Три значащие цифры в единицах unit мкс: "1.23", "12.3", "123". Возвращает
 * false, если после округления значение не меньше limit единиц (или не
 * укладывается в три цифры) - тогда нужна следующая единица или форма записи.
 */
bool threeDigits(const quint64 value, const quint64 unit, const quint64 limit, QString &text)
{
    for (int decimals = 2; decimals >= 0; decimals--) {
        const quint64 units = roundDiv(value, unit / kPow10[decimals]);

        if (units < 1000 && units < limit * kPow10[decimals]) {
            text = fixedText(units, decimals);

            return true;
        }
    }

    return false;
}

QString durationText(const quint64 value)
{
    QString text;

    if (value == 0) {
        return QStringLiteral("0 с");
    }

    if (value < static_cast<quint64>(kMs)) {
        return QString::number(value) + QStringLiteral(" мкс");
    }

    if (threeDigits(value, kMs, 1000, text)) {
        return text + QStringLiteral(" мс");
    }

    if (threeDigits(value, kSecond, 60, text)) {
        return text + QStringLiteral(" с");
    }

    const quint64 tenths = roundDiv(value, kSecond / 10);

    if (tenths < 36000) {
        return clockText(tenths, 1);
    }

    return clockText(roundDiv(value, kSecond), 0);
}

} // namespace

AxisTicks chooseTicks(const TimeUs visible, const int widthPx, const int minLabelPx)
{
    if (visible <= 0 || widthPx <= 0 || minLabelPx <= 0) {
        /* При minLabelPx <= 0 ограничения нет: подходит уже самый мелкий шаг. */
        return {1, 1};
    }

    const std::vector<TimeUs> &steps = stepSeries();
    const TimeUs required = requiredStep(visible, widthPx, minLabelPx);
    auto it = std::lower_bound(steps.begin(), steps.end(), required);

    if (it == steps.end()) {
        /* Такого крупного шага в TimeUs нет: берём самый крупный из возможных. */
        --it;
    }

    return {*it, minorStepFor(steps, static_cast<size_t>(it - steps.begin()))};
}

int axisDecimals(const TimeUs majorStep)
{
    if (majorStep <= 0) {
        return 6; // шаг неизвестен: показываем время как есть
    }

    int decimals = 0;

    while (decimals < 6 && majorStep % static_cast<TimeUs>(kPow10[6 - decimals]) != 0) {
        decimals++;
    }

    return decimals;
}

QString formatAxisTime(const TimeUs t, const TimeUs majorStep)
{
    const int decimals = axisDecimals(majorStep);
    const quint64 units = roundDiv(magnitude(t), kPow10[6 - decimals]);
    QString text = clockText(units, decimals);

    /* Значение, округлившееся до нуля, пишется без минуса. */
    if (t < 0 && units != 0) {
        text.prepend(QLatin1Char('-'));
    }

    return text;
}

QString formatClockTime(const TimeUs sinceMidnight, const TimeUs majorStep)
{
    const int decimals = axisDecimals(majorStep);

    /* У оператора % знак берётся от делимого, поэтому отрицательный остаток поправляем на сутки. */
    TimeUs inDay = sinceMidnight % kDay;

    if (inDay < 0) {
        inDay += kDay;
    }

    /* Деление с усечением, а не с округлением: подпись не показывает ещё не наступивший момент. */
    const quint64 units = static_cast<quint64>(inDay) / kPow10[6 - decimals];
    const quint64 seconds = units / kPow10[decimals];

    QString text = twoDigits(seconds / 3600);

    text += QLatin1Char(':');
    text += twoDigits(seconds / 60 % 60);
    text += QLatin1Char(':');
    text += twoDigits(seconds % 60);

    if (decimals > 0) {
        text += QLatin1Char('.');
        text += QStringLiteral("%1").arg(units % kPow10[decimals], decimals, 10, QLatin1Char('0'));
    }

    return text;
}

QString formatDuration(const TimeUs duration)
{
    QString text = durationText(magnitude(duration));

    if (duration < 0) {
        text.prepend(QLatin1Char('-'));
    }

    return text;
}

QString formatSize(const qint64 bytes)
{
    static const char *const units[] = {"Б", "КБ", "МБ", "ГБ", "ТБ", "ПБ"};

    if (bytes < 0) {
        return QStringLiteral("?");
    }

    double value = static_cast<double>(bytes);
    int unit = 0;

    while (value >= 1024.0 && unit < 5) {
        value /= 1024.0;
        unit++;
    }

    /* Байты дробей не имеют; дальше - знак после точки, пока число меньше 10, и без нулевой дроби. */
    const bool whole = (unit == 0 || value >= 9.95);
    QString number = whole ? QString::number(qRound64(value)) : QString::number(value, 'f', 1);

    if (number.endsWith(QLatin1String(".0"))) {
        number.chop(2);
    }

    return number + QLatin1Char(' ') + QString::fromUtf8(units[unit]);
}

} // namespace um
