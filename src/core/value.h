#pragma once

/*
 * Значения сигналов, которые не являются целыми числами.
 *
 * История сигнала (SignalSeries) хранит qint64, а отрезки луча ищут минимум и
 * максимум простым сравнением. Чтобы это работало для любых сигналов:
 *
 *   - число с плавающей точкой хранится ключом, который сравнивается так же, как
 *     само число (encodeDouble / decodeDouble);
 *   - строка хранится номером в таблице строк сигнала (TextTable).
 */

#include <QHash>
#include <QString>
#include <QVector>

#include <cstring>
#include <limits>

namespace um {

/*
 * Ключ числа: для любых a < b выполняется encodeDouble(a) < encodeDouble(b).
 * NaN получает ключ больше всех чисел (или меньше - у NaN со знаком).
 */
inline qint64 encodeDouble(const double value)
{
    qint64 bits = 0;

    std::memcpy(&bits, &value, sizeof(bits));

    /* У отрицательных чисел больший модуль даёт большее беззнаковое значение: разворачиваем. */
    return (bits < 0) ? (bits ^ std::numeric_limits<qint64>::max()) : bits;
}

inline double decodeDouble(const qint64 key)
{
    const qint64 bits = (key < 0) ? (key ^ std::numeric_limits<qint64>::max()) : key;
    double value = 0.0;

    std::memcpy(&value, &bits, sizeof(value));

    return value;
}

/* Строки одного сигнала: одинаковые строки получают один номер. */
class TextTable
{
public:
    /*
     * Пределы таблицы: число разных строк, их общий объём и длина одной строки
     * в символах. Строка длиннее обрезается; строки сверх пределов получают
     * номер kOverflow.
     */
    static constexpr int kMaxTexts = 100000;
    static constexpr qint64 kMaxChars = 4 * 1024 * 1024;
    static constexpr int kMaxLength = 1024;
    static constexpr qint64 kOverflow = -1;

    qint64 intern(const QString &source)
    {
        const QString text = (source.size() > kMaxLength) ? source.left(kMaxLength) : source;
        const auto it = m_index.constFind(text);

        if (it != m_index.constEnd()) {
            return it.value();
        }

        if (m_texts.size() >= kMaxTexts || m_chars + text.size() > kMaxChars) {
            return kOverflow;
        }

        const int id = m_texts.size();

        m_texts.append(text);
        m_index.insert(text, id);
        m_chars += text.size();

        return id;
    }

    /* Строка по номеру; для kOverflow и неизвестных номеров - многоточие. */
    QString at(const qint64 id) const
    {
        if (id >= 0 && id < m_texts.size()) {
            return m_texts[static_cast<int>(id)];
        }

        return QStringLiteral("…");
    }

    int size() const { return m_texts.size(); }

private:
    QVector<QString> m_texts;
    QHash<QString, int> m_index;
    qint64 m_chars = 0;
};

} // namespace um
