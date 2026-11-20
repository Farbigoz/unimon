#include "unimon/core/csvexport.h"

#include <QDateTime>
#include <QIODevice>
#include <QSaveFile>

#include <algorithm>
#include <functional>
#include <memory>
#include <queue>
#include <utility>
#include <vector>

namespace um {

namespace {

/* Сколько устройство считается живым после последнего пакета: как на графике (waveformview.cpp, kHoldUs). */
constexpr TimeUs kHoldUs = 3000000;

/* Сколько байт копится перед записью в устройство. */
constexpr int kFlushBytes = 1 << 20;

/* Через сколько смен зовётся progress. */
constexpr qint64 kProgressStep = 32768;

/* Деление с округлением к минус бесконечности: время на оси бывает и отрицательным. */
qint64 floorDiv(const qint64 a, const qint64 b)
{
    const qint64 q = a / b;

    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

/* Конец приёма эпохи, как в core/trace.cpp: конец последнего интервала с этой эпохой. */
bool epochEnd(const QVector<AxisSpan> &spans, const quint32 epoch, TimeUs &end)
{
    const auto it = std::upper_bound(spans.begin(), spans.end(), epoch,
                                     [](const quint32 e, const AxisSpan &s) { return e < s.epoch; });

    if (it == spans.begin() || (it - 1)->epoch != epoch) {
        return false;
    }

    end = (it - 1)->end;

    return true;
}

bool textual(const SignalInfo &s)
{
    return s.kind == ValueKind::Enum || s.kind == ValueKind::Text;
}

class Formatter
{
public:
    Formatter(const CsvExportOptions &options, const qint64 originWallMs)
        : m_sep(options.separator.toLatin1()), m_decimal(options.decimal.toLatin1()), m_originWallMs(originWallMs)
    {
    }

    char sep() const { return m_sep; }

    /* Ячейка с текстом: в кавычках, если в нём разделитель, кавычка или перевод строки. */
    QByteArray text(const QString &value) const
    {
        QByteArray bytes = value.toUtf8();

        if (bytes.contains(m_sep) || bytes.contains('"') || bytes.contains('\n') || bytes.contains('\r')) {
            bytes.replace("\"", "\"\"");
            bytes.prepend('"');
            bytes.append('"');
        }

        return bytes;
    }

    QByteArray number(const double value, const int digits) const
    {
        QByteArray bytes = QByteArray::number(value, 'g', digits);

        if (m_decimal != '.') {
            bytes.replace('.', m_decimal);
        }

        return bytes;
    }

    /* Значение, как на экране, но без единицы; числа - числами. */
    QByteArray value(const SignalInfo &s, const qint64 v) const
    {
        switch (s.kind) {
        case ValueKind::Enum: {
            const QString name = s.dict ? s.dict->nameOf(v) : QString();

            return text(name.isEmpty() ? QStringLiteral("?%1").arg(v) : name);
        }
        case ValueKind::Text:
            return text(s.texts ? s.texts->at(v) : QString());
        case ValueKind::Bool:
            return QByteArray::number(v);
        case ValueKind::Float:
            return number(Registry::toNumber(s, v), Registry::significantDigits(s));
        case ValueKind::Unsigned:
        case ValueKind::Signed:
            break;
        }

        if (s.scaled()) {
            return number(Registry::toNumber(s, v), Registry::significantDigits(s));
        }

        if (s.format != NumberFormat::Dec) {
            /* hex и bin - как на экране, только без единицы (formatValue приписывает её через пробел). */
            QString shown = Registry::formatValue(s, v);

            if (!s.unit.isEmpty() && shown.endsWith(QLatin1Char(' ') + s.unit)) {
                shown.chop(s.unit.size() + 1);
            }

            return text(shown);
        }

        return (s.kind == ValueKind::Unsigned) ? QByteArray::number(static_cast<quint64>(v)) : QByteArray::number(v);
    }

    /* Сохранённое число без масштаба; у строк пусто. */
    QByteArray raw(const SignalInfo &s, const qint64 v) const
    {
        switch (s.kind) {
        case ValueKind::Text:
            return QByteArray();
        case ValueKind::Float:
            return number(decodeDouble(v), Registry::significantDigits(s));
        case ValueKind::Unsigned:
            return QByteArray::number(static_cast<quint64>(v));
        default:
            break;
        }

        return QByteArray::number(v);
    }

    /* Секунды от начала захвата: ровно шесть знаков после запятой, без округления через double. */
    void elapsed(QByteArray &out, const TimeUs t) const
    {
        char buffer[32];
        char *end = buffer + sizeof(buffer);
        char *p = end;
        const bool negative = t < 0;
        quint64 v = negative ? 0 - static_cast<quint64>(t) : static_cast<quint64>(t);

        for (int i = 0; i < 6; i++) {
            *--p = static_cast<char>('0' + v % 10);
            v /= 10;
        }

        *--p = m_decimal;

        do {
            *--p = static_cast<char>('0' + v % 10);
            v /= 10;
        } while (v != 0);

        if (negative) {
            *--p = '-';
        }

        out.append(p, static_cast<int>(end - p));
    }

    /* Время суток по часам ПК, местное: "2026-11-19 14:32:05,123". Без начала захвата по календарю - пусто. */
    void wall(QByteArray &out, const TimeUs t)
    {
        if (m_originWallMs == 0) {
            return;
        }

        const qint64 ms = m_originWallMs + floorDiv(t, 1000);
        const qint64 second = floorDiv(ms, 1000);
        const int milli = static_cast<int>(ms - second * 1000);

        /* Дата и время меняются раз в секунду, а строк в секунде бывают тысячи. */
        if (second != m_wallSecond || m_wallText.isEmpty()) {
            m_wallSecond = second;
            m_wallText = QDateTime::fromMSecsSinceEpoch(second * 1000).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")).toLatin1();
        }

        out.append(m_wallText);
        out.append(m_decimal);
        out.append(static_cast<char>('0' + milli / 100));
        out.append(static_cast<char>('0' + milli / 10 % 10));
        out.append(static_cast<char>('0' + milli % 10));
    }

private:
    char m_sep;
    char m_decimal;
    qint64 m_originWallMs;
    qint64 m_wallSecond = 0;
    QByteArray m_wallText;
};

/* Колонка: сигнал, его отсчёты на оси и значение, действующее на текущей строке. */
struct Column {
    const SignalInfo &info;
    QVector<AxisSpan> spans;
    TraceReader reader;
    int size = 0; // отсчётов к началу экспорта: принятое позже не пишется
    int next = 0; // следующий отсчёт участка
    int end = 0;  // первый отсчёт после участка

    /* Действующее значение: отсчёт cur (-1 - нет) держится до следующего той же эпохи или до holdEnd включительно. */
    int cur = -1;
    bool heldByNext = false;
    bool hasEnd = false;
    TimeUs holdEnd = 0;
    QByteArray cell;
    QByteArray rawCell;
    QByteArray pathCell; // длинная форма: путь и единица, готовые для ячейки
    QByteArray unitCell;

    Column(const Registry &registry, const int id, const TimeMode mode)
        : info(registry.signal(id)),
          spans(axisSpans(registry.device(registry.group(info.group).device).clock, mode, registry.now(), kHoldUs)),
          reader(info.series, registry.device(registry.group(info.group).device).clock, mode),
          size(info.series.size())
    {
    }

    /* Первый отсчёт со временем > t среди первых size. */
    int upper(const TimeUs t) const
    {
        int lo = 0;
        int hi = size;

        while (lo < hi) {
            const int mid = lo + (hi - lo) / 2;

            if (reader.timeAt(mid) <= t) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }

        return lo;
    }

    void setCurrent(const int i, const Formatter &f, const bool raw)
    {
        cur = i;

        if (i < 0) {
            return;
        }

        const quint32 epoch = reader.epochAt(i);
        const qint64 v = reader.valueAt(i);

        heldByNext = (i + 1 < size && reader.epochAt(i + 1) == epoch);
        hasEnd = heldByNext || epochEnd(spans, epoch, holdEnd);
        cell = f.value(info, v);

        if (raw) {
            rawCell = f.raw(info, v);
        }
    }

    bool known(const TimeUs t) const { return cur >= 0 && (heldByNext || (hasEnd && t <= holdEnd)); }
};

class Exporter
{
public:
    Exporter(const Registry &registry, const CsvExportOptions &options, QIODevice *out, const CsvProgress &progress)
        : m_registry(registry), m_options(options), m_out(out), m_progress(progress),
          m_format(options, registry.originWallMs())
    {
    }

    CsvExportResult run()
    {
        if (!prepare()) {
            return m_result;
        }

        if (m_options.bom && !m_options.continuation) {
            m_buffer.append("\xEF\xBB\xBF");
        }

        if (!m_options.continuation) {
            header();
        }

        const bool ok = (m_options.form == CsvForm::Wide) ? wide() : longForm();

        if (ok && flush()) {
            m_result.ok = true;
        }

        return m_result;
    }

private:
    bool fail(const QString &text)
    {
        m_result.error = text;

        return false;
    }

    bool prepare()
    {
        const QChar sep = m_options.separator;
        const QChar dec = m_options.decimal;

        if (!m_out || !m_out->isWritable()) {
            return fail(QStringLiteral("Файл не открыт на запись."));
        }

        if (sep != QLatin1Char(';') && sep != QLatin1Char(',') && sep != QLatin1Char('\t')) {
            return fail(QStringLiteral("Разделитель - точка с запятой, запятая или табуляция."));
        }

        if (dec != QLatin1Char(',') && dec != QLatin1Char('.')) {
            return fail(QStringLiteral("Десятичный знак - запятая или точка."));
        }

        if (sep == dec) {
            return fail(QStringLiteral("Разделитель и десятичный знак совпадают."));
        }

        if (m_options.from > m_options.to) {
            return fail(QStringLiteral("Начало участка позже его конца."));
        }

        QStringList seen;

        for (const QString &path : m_options.signalPaths) {
            if (seen.contains(path)) {
                continue;
            }

            const int id = m_registry.findSignal(path);

            if (id < 0) {
                return fail(QStringLiteral("Нет сигнала %1.").arg(path));
            }

            seen.append(path);
            m_columns.push_back(std::make_unique<Column>(m_registry, id, m_options.timeMode));
        }

        if (m_columns.empty()) {
            return fail(QStringLiteral("Не выбрано ни одного сигнала."));
        }

        for (const auto &c : m_columns) {
            if (m_options.hasFrom()) {
                c->next = c->upper(m_options.from);
                c->setCurrent(c->next - 1, m_format, m_options.raw);
            }

            c->end = m_options.hasTo() ? qMax(c->next, c->upper(m_options.to)) : c->size;
            m_total += c->end - c->next;
        }

        return true;
    }

    void time(const TimeUs t)
    {
        if (m_options.time != CsvTime::Wall) {
            m_format.elapsed(m_buffer, t);
        }

        if (m_options.time == CsvTime::Both) {
            m_buffer.append(m_format.sep());
        }

        if (m_options.time != CsvTime::Elapsed) {
            m_format.wall(m_buffer, t);
        }
    }

    void timeHeader()
    {
        if (m_options.time != CsvTime::Wall) {
            m_buffer.append(m_format.text(QStringLiteral("time, s")));
        }

        if (m_options.time == CsvTime::Both) {
            m_buffer.append(m_format.sep());
        }

        if (m_options.time != CsvTime::Elapsed) {
            m_buffer.append(m_format.text(QStringLiteral("wall time")));
        }
    }

    void header()
    {
        const char sep = m_format.sep();

        timeHeader();

        if (m_options.form == CsvForm::Long) {
            m_buffer.append(sep);
            m_buffer.append("signal");
            m_buffer.append(sep);
            m_buffer.append("value");
            m_buffer.append(sep);
            m_buffer.append("unit");

            if (m_options.raw) {
                m_buffer.append(sep);
                m_buffer.append("raw");
            }
        } else {
            for (const auto &c : m_columns) {
                const SignalInfo &s = c->info;
                const bool withUnit = !s.unit.isEmpty() && !textual(s);

                m_buffer.append(sep);
                m_buffer.append(m_format.text(withUnit ? s.path + QStringLiteral(", ") + s.unit : s.path));

                if (m_options.raw) {
                    m_buffer.append(sep);
                    m_buffer.append(m_format.text(s.path + QStringLiteral(", raw")));
                }
            }
        }

        m_buffer.append("\r\n");
    }

    void wideRow(const TimeUs t)
    {
        const char sep = m_format.sep();

        time(t);

        for (const auto &c : m_columns) {
            const bool known = c->known(t);

            m_buffer.append(sep);

            if (known) {
                m_buffer.append(c->cell);
            }

            if (m_options.raw) {
                m_buffer.append(sep);

                if (known) {
                    m_buffer.append(c->rawCell);
                }
            }
        }

        m_buffer.append("\r\n");
        m_result.rows++;
    }

    void longRow(const TimeUs t, const Column &c, const bool known)
    {
        const char sep = m_format.sep();

        time(t);
        m_buffer.append(sep);
        m_buffer.append(c.pathCell);
        m_buffer.append(sep);

        if (known) {
            m_buffer.append(c.cell);
        }

        m_buffer.append(sep);
        m_buffer.append(c.unitCell);

        if (m_options.raw) {
            m_buffer.append(sep);

            if (known) {
                m_buffer.append(c.rawCell);
            }
        }

        m_buffer.append("\r\n");
        m_result.rows++;
    }

    /* Отсчёт сделан; false - писать дальше нельзя (ошибка записи или отмена). */
    bool step()
    {
        m_done++;

        if (m_buffer.size() >= kFlushBytes && !flush()) {
            return false;
        }

        if (m_progress && m_done % kProgressStep == 0 && !m_progress(m_done, m_total)) {
            m_result.cancelled = true;

            return false;
        }

        return true;
    }

    bool finish()
    {
        if (m_progress && !m_progress(m_done, m_total)) {
            m_result.cancelled = true;

            return false;
        }

        return true;
    }

    using Entry = std::pair<TimeUs, size_t>;
    using Queue = std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>>;

    /* Слияние по k указателям: каждый сигнал уже упорядочен, в куче по одному отсчёту от сигнала. */
    void fill(Queue &queue) const
    {
        for (size_t k = 0; k < m_columns.size(); k++) {
            const Column &c = *m_columns[k];

            if (c.next < c.end) {
                queue.push({c.reader.timeAt(c.next), k});
            }
        }
    }

    bool wide()
    {
        Queue queue;
        TimeUs last = std::numeric_limits<TimeUs>::min();

        if (m_options.hasFrom()) {
            if (!m_options.continuation) {
                wideRow(m_options.from);
            }

            last = m_options.from;
        }

        fill(queue);

        while (!queue.empty()) {
            /* Время отсчётов почти всегда не убывает (см. TraceReader::lowerBound); строки - всегда. */
            const TimeUs t = qMax(queue.top().first, last);

            /* Все сигналы, сменившиеся в этот момент, - в одну строку; у сигнала берётся последняя смена момента. */
            while (!queue.empty() && queue.top().first <= t) {
                const size_t k = queue.top().second;
                Column &c = *m_columns[k];

                queue.pop();

                while (c.next < c.end && c.reader.timeAt(c.next) <= t) {
                    c.next++;

                    if (!step()) {
                        return false;
                    }
                }

                c.setCurrent(c.next - 1, m_format, m_options.raw);

                if (c.next < c.end) {
                    queue.push({c.reader.timeAt(c.next), k});
                }
            }

            wideRow(t);
            last = t;
        }

        return finish();
    }

    bool longForm()
    {
        Queue queue;
        TimeUs last = std::numeric_limits<TimeUs>::min();

        for (const auto &c : m_columns) {
            c->pathCell = m_format.text(c->info.path);
            c->unitCell = textual(c->info) ? QByteArray() : m_format.text(c->info.unit);
        }

        /* Состояние на начало участка: строка на каждый сигнал, неизвестное значение - пустое. */
        if (m_options.hasFrom()) {
            for (const auto &c : m_columns) {
                if (!m_options.continuation) {
                    longRow(m_options.from, *c, c->known(m_options.from));
                }
            }

            last = m_options.from;
        }

        fill(queue);

        while (!queue.empty()) {
            const TimeUs t = qMax(queue.top().first, last);
            const size_t k = queue.top().second;
            Column &c = *m_columns[k];

            queue.pop();
            c.cell = m_format.value(c.info, c.reader.valueAt(c.next));

            if (m_options.raw) {
                c.rawCell = m_format.raw(c.info, c.reader.valueAt(c.next));
            }

            longRow(t, c, true);
            c.next++;
            last = t;

            if (c.next < c.end) {
                queue.push({c.reader.timeAt(c.next), k});
            }

            if (!step()) {
                return false;
            }
        }

        return finish();
    }

    bool flush()
    {
        if (m_buffer.isEmpty()) {
            return true;
        }

        if (m_out->write(m_buffer) != m_buffer.size()) {
            return fail(QStringLiteral("Ошибка записи: %1").arg(m_out->errorString()));
        }

        m_buffer.clear();

        return true;
    }

    const Registry &m_registry;
    const CsvExportOptions &m_options;
    QIODevice *m_out;
    const CsvProgress &m_progress;
    Formatter m_format;
    std::vector<std::unique_ptr<Column>> m_columns;
    QByteArray m_buffer;
    qint64 m_total = 0;
    qint64 m_done = 0;
    CsvExportResult m_result;
};

} // namespace

CsvExportResult exportCsv(const Registry &registry, const CsvExportOptions &options, QIODevice *out,
                          const CsvProgress &progress)
{
    return Exporter(registry, options, out, progress).run();
}

CsvExportResult exportCsvFile(const Registry &registry, const CsvExportOptions &options, const QString &path,
                              const CsvProgress &progress)
{
    QSaveFile file(path);
    CsvExportResult result;

    if (!file.open(QIODevice::WriteOnly)) {
        result.error = QStringLiteral("Не удалось открыть %1 на запись: %2").arg(path, file.errorString());

        return result;
    }

    result = exportCsv(registry, options, &file, progress);

    if (!result.ok) {
        file.cancelWriting();

        return result;
    }

    if (!file.commit()) {
        result.ok = false;
        result.error = QStringLiteral("Не удалось записать %1: %2").arg(path, file.errorString());
    }

    return result;
}

} // namespace um
