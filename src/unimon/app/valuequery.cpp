#include "unimon/app/valuequery.h"

#include <cmath>

namespace um {

bool valueMatches(const SignalInfo &signal, const ValueQuery &query, const qint64 value)
{
    switch (signal.kind) {
    case ValueKind::Enum:
        return (query.op == ValueQuery::Op::NotEqual) ? value != query.code : value == query.code;
    case ValueKind::Text: {
        const QString text = signal.texts ? signal.texts->at(value) : QString();

        return text.contains(query.text, Qt::CaseInsensitive);
    }
    case ValueKind::Bool:
    case ValueKind::Unsigned:
    case ValueKind::Signed:
    case ValueKind::Float:
        break;
    }

    const double v = Registry::toNumber(signal, value);

    if (std::isnan(v)) {
        return query.op == ValueQuery::Op::NotEqual;
    }

    /*
     * Равенство - с допуском в последних знаках: число с масштабом (0.1 * 3) не
     * совпадает с набранным "0.3" до бита, а пользователь ищет то, что видит.
     */
    const double tolerance = 1e-9 * qMax(std::fabs(v), std::fabs(query.number)) + 1e-12;
    const bool equal = std::fabs(v - query.number) <= tolerance;

    switch (query.op) {
    case ValueQuery::Op::Equal:
    case ValueQuery::Op::Contains:
        return equal;
    case ValueQuery::Op::NotEqual:
        return !equal;
    case ValueQuery::Op::Less:
        return !equal && v < query.number;
    case ValueQuery::Op::Greater:
        return !equal && v > query.number;
    }

    return false;
}

bool findValueStart(const TraceReader &reader, const SignalInfo &signal, const ValueQuery &query, const TimeUs from,
                    const bool forward, const bool inclusive, TimeUs &found)
{
    const int size = reader.size();

    /* Начало отрезка: условие выполнено здесь и не выполнялось на предыдущем отсчёте той же эпохи. */
    const auto startsAt = [&](const int i) {
        if (!valueMatches(signal, query, reader.valueAt(i))) {
            return false;
        }

        return i == 0 || reader.epochAt(i) != reader.epochAt(i - 1)
               || !valueMatches(signal, query, reader.valueAt(i - 1));
    };

    if (forward) {
        for (int i = reader.lowerBound(inclusive ? from : from + 1); i < size; i++) {
            if (startsAt(i)) {
                found = reader.timeAt(i);
                return true;
            }
        }

        return false;
    }

    for (int i = reader.lowerBound(inclusive ? from + 1 : from) - 1; i >= 0; i--) {
        if (startsAt(i)) {
            found = reader.timeAt(i);
            return true;
        }
    }

    return false;
}

} // namespace um
