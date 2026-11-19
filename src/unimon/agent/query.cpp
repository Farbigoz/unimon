#include "unimon/agent/query.h"

#include "unimon/core/csvexport.h"
#include "unimon/core/trace.h"
#include "unimon/io/archivereader.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QJsonValue>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <queue>
#include <vector>

namespace um {

namespace {

/* Сколько устройство считается живым после последнего пакета: как в экране графика (waveformview.cpp, kHoldUs). */
constexpr TimeUs kHoldUs = 3000000;

/* Границы времени "без ограничения"; с запасом, чтобы t + 1 не переполнялось. */
constexpr TimeUs kTimeMin = -(Q_INT64_C(1) << 60);
constexpr TimeUs kTimeMax = Q_INT64_C(1) << 60;

/* Наибольшее время и число, которое принимается в аргументах. */
constexpr double kMaxArg = 9e15;

constexpr int kSpanLimit = 50;       // интервалов приёма на устройство в capture_info
constexpr int kEnumDictLimit = 100;  // имён enum в list_signals
constexpr int kManyValues = 64;      // с этого числа разных значений durations не даёт разбивку по значениям
constexpr int kDistinctCap = 100000; // сколько разных значений учитывается в stats
constexpr int kMaxSignals = 100;     // сигналов в одном запросе value_at и timeline
constexpr int kMaxExportSignals = 2000; // сигналов в export_csv
constexpr int kMaxMarks = 1000;
constexpr int kOverviewLimit = 50;    // частей, промежутков, перезапусков, интервалов приёма в archive_overview
constexpr int kMaxMarkText = 4000;

/* Ошибка инструмента: бросается из разбора аргументов и ловится в CaptureQuery::call. */
struct ToolError {
    QString text;
};

[[noreturn]] void fail(const QString &text)
{
    throw ToolError{text};
}

QString kindName(const ValueKind kind)
{
    switch (kind) {
    case ValueKind::Bool:
        return QStringLiteral("bool");
    case ValueKind::Unsigned:
        return QStringLiteral("unsigned");
    case ValueKind::Signed:
        return QStringLiteral("signed");
    case ValueKind::Float:
        return QStringLiteral("float");
    case ValueKind::Enum:
        return QStringLiteral("enum");
    case ValueKind::Text:
        return QStringLiteral("text");
    }

    return QString();
}

bool numeric(const ValueKind kind)
{
    return kind != ValueKind::Enum && kind != ValueKind::Text;
}

/* ---------- описания инструментов ---------- */

QJsonObject prop(const QString &type, const QString &description)
{
    return QJsonObject{{QStringLiteral("type"), type}, {QStringLiteral("description"), description}};
}

QJsonObject enumProp(const QStringList &values, const QString &description)
{
    QJsonObject o = prop(QStringLiteral("string"), description);

    o.insert(QStringLiteral("enum"), QJsonArray::fromStringList(values));

    return o;
}

QJsonObject arrayProp(const QString &description, const int maxItems)
{
    QJsonObject o = prop(QStringLiteral("array"), description);

    o.insert(QStringLiteral("items"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    o.insert(QStringLiteral("minItems"), 1);
    o.insert(QStringLiteral("maxItems"), maxItems);

    return o;
}

QJsonObject limitProp(const int def, const int max, const QString &what)
{
    QJsonObject o = prop(QStringLiteral("integer"), QStringLiteral("Maximum number of %1 to return (default %2, values above %3 are cut to %3).").arg(what).arg(def).arg(max));

    o.insert(QStringLiteral("minimum"), 1);

    return o;
}

QJsonObject offsetProp()
{
    QJsonObject o = prop(QStringLiteral("integer"), QStringLiteral("Number of items to skip, for paging (default 0)."));

    o.insert(QStringLiteral("minimum"), 0);

    return o;
}

QJsonObject timeProp(const QString &description)
{
    return prop(QStringLiteral("integer"), description);
}

QJsonObject signalProp()
{
    return prop(QStringLiteral("string"), QStringLiteral("Signal path exactly as listed by list_signals, e.g. \"DEV/GROUP/FIELD\"."));
}

QJsonObject makeTool(const QString &name, const QString &description, const QJsonObject &properties,
                     const QStringList &required = QStringList())
{
    QJsonObject schema{{QStringLiteral("type"), QStringLiteral("object")},
                       {QStringLiteral("properties"), properties},
                       {QStringLiteral("additionalProperties"), false}};

    if (!required.isEmpty()) {
        schema.insert(QStringLiteral("required"), QJsonArray::fromStringList(required));
    }

    return QJsonObject{{QStringLiteral("name"), name},
                       {QStringLiteral("description"), description},
                       {QStringLiteral("inputSchema"), schema}};
}

const QString kFromTo = QStringLiteral(
    "Times are integer microseconds (us) from the start of the capture, on the common axis in device-time mode. "
    "Both interval ends are inclusive.");

QJsonArray buildTools()
{
    const QString kWindowFrom = QStringLiteral("Start of the interval, us. Default: beginning of the capture.");
    const QString kWindowTo = QStringLiteral("End of the interval, us. Default: end of the capture.");
    QJsonArray tools;

    tools.append(makeTool(
        QStringLiteral("capture_info"),
        QStringLiteral("Overview of the open capture: duration (us), user's capture note, number of marks, the files the "
                       "capture was opened from (path, start_us, end_us on the capture axis, damaged; several files of an "
                       "archive split in time lie one after another on one axis, a gap between them is a period without "
                       "data; empty for a live capture), and per device: "
                       "name, origin, number of groups and signals, packet counters (packets, lost, duplicates, undecoded), "
                       "number of device restarts and the receive spans (intervals of continuous reception, us; the latest %1 "
                       "are shown, see receive_spans_total). Also the total number of stored samples and how many old samples "
                       "were already dropped because of the history limit (history_trimmed). Call this first. For a large archive opened "
                       "by parts (by_parts=true) it returns archive_overview instead: the detailed tools then work on the "
                       "window loaded by load_window.")
            .arg(kSpanLimit),
        QJsonObject()));

    tools.append(makeTool(
        QStringLiteral("list_signals"),
        QStringLiteral("List signals of the capture. Each item: path, kind (bool/unsigned/signed/float/enum/text), bits, unit, "
                       "scale/offset if the raw code is scaled to a physical value, values (code -> name) for enums, "
                       "samples (number of stored value changes) and first_sample_us / last_sample_us. "
                       "Results are paged: see total, truncated, next_offset."),
        QJsonObject{{QStringLiteral("filter"),
                     prop(QStringLiteral("string"), QStringLiteral("Case-insensitive substring of the signal path. Default: all signals."))},
                    {QStringLiteral("limit"), limitProp(200, 2000, QStringLiteral("signals"))},
                    {QStringLiteral("offset"), offsetProp()}}));

    tools.append(makeTool(
        QStringLiteral("value_at"),
        QStringLiteral("Value of each listed signal at one moment. A value is held from its sample until the next sample of the same "
                       "device run; after a device restart it is unknown until the first sample of the new run, and outside "
                       "receive spans it is unknown too (known=false). \"value\" is the stored raw number (absent for text), "
                       "\"number\" the scaled physical value when the signal has scale/offset, \"text\" the formatted value "
                       "with unit or enum name, \"since_us\" the time of the sample that set the value. ")
            + kFromTo,
        QJsonObject{{QStringLiteral("signals"), arrayProp(QStringLiteral("Signal paths."), kMaxSignals)},
                    {QStringLiteral("time_us"), timeProp(QStringLiteral("The moment, us."))}},
        {QStringLiteral("signals"), QStringLiteral("time_us")}));

    tools.append(makeTool(
        QStringLiteral("changes"),
        QStringLiteral("Value changes of one signal on an interval, oldest first: [{t_us, value, text}]. Only stored samples are "
                       "listed (the history keeps changes only). restart=true marks the first sample after a device restart "
                       "(the value was unknown before it). Paged by limit/offset; see total, truncated, next_offset. ")
            + kFromTo,
        QJsonObject{{QStringLiteral("signal"), signalProp()},
                    {QStringLiteral("from_us"), timeProp(kWindowFrom)},
                    {QStringLiteral("to_us"), timeProp(kWindowTo)},
                    {QStringLiteral("limit"), limitProp(200, 2000, QStringLiteral("changes"))},
                    {QStringLiteral("offset"), offsetProp()}},
        {QStringLiteral("signal")}));

    tools.append(makeTool(
        QStringLiteral("timeline"),
        QStringLiteral("Merged chronological list of value changes of several signals on an interval: [{t_us, signal, value, text}], "
                       "oldest first (equal times keep the order of the signals argument). Use it to see the order of events "
                       "across signals. Returns the first `limit` events; see total and truncated. ")
            + kFromTo,
        QJsonObject{{QStringLiteral("signals"), arrayProp(QStringLiteral("Signal paths."), kMaxSignals)},
                    {QStringLiteral("from_us"), timeProp(QStringLiteral("Start of the interval, us."))},
                    {QStringLiteral("to_us"), timeProp(QStringLiteral("End of the interval, us."))},
                    {QStringLiteral("limit"), limitProp(300, 2000, QStringLiteral("events"))}},
        {QStringLiteral("signals"), QStringLiteral("from_us"), QStringLiteral("to_us")}));

    tools.append(makeTool(
        QStringLiteral("find"),
        QStringLiteral("Find the moments when a condition on a signal BECOMES true (start of each stretch where it holds): "
                       "[{t_us, value, text, duration_us}], where duration_us is how long the condition held (null if it still "
                       "held at the end of the data). Numbers are compared after scaling (physical value, in the signal's "
                       "unit). For enum signals value may be the value name (eq/ne only) or the raw code; for text signals "
                       "value is a string (eq, ne, or contains = case-insensitive substring). Unknown periods (after a restart, "
                       "outside receive spans) never satisfy the condition. Stretches that start inside the interval are "
                       "reported. Forward is oldest first; backward is newest first. If truncated, continue from next_us. ")
            + kFromTo,
        QJsonObject{{QStringLiteral("signal"), signalProp()},
                    {QStringLiteral("op"), enumProp({QStringLiteral("eq"), QStringLiteral("ne"), QStringLiteral("lt"),
                                                     QStringLiteral("le"), QStringLiteral("gt"), QStringLiteral("ge"),
                                                     QStringLiteral("contains")},
                                                    QStringLiteral("Comparison operator."))},
                    {QStringLiteral("value"),
                     QJsonObject{{QStringLiteral("description"), QStringLiteral("Number, enum value name or text to compare with.")},
                                 {QStringLiteral("type"), QJsonArray{QStringLiteral("number"), QStringLiteral("string"), QStringLiteral("boolean")}}}},
                    {QStringLiteral("from_us"), timeProp(kWindowFrom)},
                    {QStringLiteral("to_us"), timeProp(kWindowTo)},
                    {QStringLiteral("backward"), prop(QStringLiteral("boolean"), QStringLiteral("Search from the end of the interval backwards (default false)."))},
                    {QStringLiteral("limit"), limitProp(50, 500, QStringLiteral("matches"))}},
        {QStringLiteral("signal"), QStringLiteral("op"), QStringLiteral("value")}));

    tools.append(makeTool(
        QStringLiteral("durations"),
        QStringLiteral("How long a signal stayed in each value on an interval (only known time counts). A stay is an uninterrupted "
                       "period with one value. Gives overall stay statistics (count, min_us, max_us, mean_us), per value "
                       "{count, total_us, min_us, max_us, mean_us} sorted by total time (omitted when the signal has more than "
                       "64 distinct values, e.g. an ADC), and the `top` longest stays [{t_us, value, text, duration_us}]. "
                       "Stays are clipped to the interval. ")
            + kFromTo,
        QJsonObject{{QStringLiteral("signal"), signalProp()},
                    {QStringLiteral("from_us"), timeProp(kWindowFrom)},
                    {QStringLiteral("to_us"), timeProp(kWindowTo)},
                    {QStringLiteral("top"), limitProp(10, 100, QStringLiteral("longest stays"))}},
        {QStringLiteral("signal")}));

    tools.append(makeTool(
        QStringLiteral("stats"),
        QStringLiteral("Statistics of one signal on an interval. Numeric signals: min, max and time-weighted mean of the scaled "
                       "value (in the signal's unit), over known time only. All signals: changes (stored samples in the interval), "
                       "known_us (time with a known value), and for enum/text signals the number of distinct values. ")
            + kFromTo,
        QJsonObject{{QStringLiteral("signal"), signalProp()},
                    {QStringLiteral("from_us"), timeProp(kWindowFrom)},
                    {QStringLiteral("to_us"), timeProp(kWindowTo)}},
        {QStringLiteral("signal")}));

    tools.append(makeTool(
        QStringLiteral("list_marks"),
        QStringLiteral("The capture note and all marks (annotations on the capture): id, kind (point/interval), start_us, end_us, "
                       "duration_us, signal (optional), text, author (user/agent/host). Times are us from the start of the capture."),
        QJsonObject()));

    tools.append(makeTool(
        QStringLiteral("add_mark"),
        QStringLiteral("Add a mark (author: agent) to the capture to point the user to a moment or interval. Returns its id. ")
            + kFromTo,
        QJsonObject{{QStringLiteral("kind"), enumProp({QStringLiteral("point"), QStringLiteral("interval")}, QStringLiteral("Mark kind."))},
                    {QStringLiteral("start_us"), timeProp(QStringLiteral("Moment of a point, or start of an interval, us."))},
                    {QStringLiteral("end_us"), timeProp(QStringLiteral("End of an interval, us (required for interval, at least start_us)."))},
                    {QStringLiteral("signal"), prop(QStringLiteral("string"), QStringLiteral("Optional signal path the mark is about."))},
                    {QStringLiteral("text"), prop(QStringLiteral("string"), QStringLiteral("Short description of what is here."))}},
        {QStringLiteral("kind"), QStringLiteral("start_us"), QStringLiteral("text")}));

    tools.append(makeTool(
        QStringLiteral("update_mark"),
        QStringLiteral("Change a mark created by the agent (marks created by the user are read-only). Only the given fields change. "
                       "A point has no end_us. An empty signal removes the signal link. ")
            + kFromTo,
        QJsonObject{{QStringLiteral("id"), prop(QStringLiteral("integer"), QStringLiteral("Mark id from list_marks."))},
                    {QStringLiteral("text"), prop(QStringLiteral("string"), QStringLiteral("New description."))},
                    {QStringLiteral("start_us"), timeProp(QStringLiteral("New start (or moment of a point), us."))},
                    {QStringLiteral("end_us"), timeProp(QStringLiteral("New end of an interval, us."))},
                    {QStringLiteral("signal"), prop(QStringLiteral("string"), QStringLiteral("New signal path; empty string clears."))}},
        {QStringLiteral("id")}));

    tools.append(makeTool(
        QStringLiteral("remove_mark"),
        QStringLiteral("Delete a mark created by the agent (marks created by the user are read-only)."),
        QJsonObject{{QStringLiteral("id"), prop(QStringLiteral("integer"), QStringLiteral("Mark id from list_marks."))}},
        {QStringLiteral("id")}));

    tools.append(makeTool(
        QStringLiteral("show"),
        QStringLiteral("Ask the user's window to show a moment or an interval of the capture. Give exactly one of: time_us; "
                       "from_us together with to_us; mark_id. ")
            + kFromTo,
        QJsonObject{{QStringLiteral("time_us"), timeProp(QStringLiteral("A moment, us."))},
                    {QStringLiteral("from_us"), timeProp(QStringLiteral("Start of the interval, us."))},
                    {QStringLiteral("to_us"), timeProp(QStringLiteral("End of the interval, us."))},
                    {QStringLiteral("mark_id"), prop(QStringLiteral("integer"), QStringLiteral("Show the place of this mark."))}}));

    tools.append(makeTool(
        QStringLiteral("export_csv"),
        QStringLiteral("Write the value history of signals to a CSV file on this computer (for pandas, Excel or your own scripts) "
                       "instead of paging through changes/timeline. Forms: \"long\" - one row per value change, rows of all "
                       "signals merged in time order: time, signal, value, unit[, raw]; \"wide\" - one row per moment when any "
                       "of the signals changes, one column per signal (header \"path, unit\"), values held forward. The time "
                       "column is seconds from the start of the capture with 6 decimals (exact us), device-time mode; "
                       "time=wall/both adds the local wall-clock time \"YYYY-MM-DD hh:mm:ss.mmm\". Values are scaled physical "
                       "numbers (no unit inside), enum names, texts (quoted when needed); raw=true adds the stored raw number. "
                       "An unknown value (before the first sample, after a device restart until the first sample of the new run) "
                       "is an empty cell; wide form never holds a value across a restart. With from_us the first row(s) give the "
                       "state at from_us. The file is written completely or not at all. Returns rows (data rows without header). ")
            + kFromTo,
        QJsonObject{{QStringLiteral("signals"), arrayProp(QStringLiteral("Signal paths, in column order."), kMaxExportSignals)},
                    {QStringLiteral("path"), prop(QStringLiteral("string"), QStringLiteral("Absolute path of the output file, must end with .csv; an existing file is replaced."))},
                    {QStringLiteral("from_us"), timeProp(kWindowFrom)},
                    {QStringLiteral("to_us"), timeProp(kWindowTo)},
                    {QStringLiteral("form"), enumProp({QStringLiteral("long"), QStringLiteral("wide")}, QStringLiteral("Table form (default long)."))},
                    {QStringLiteral("time"), enumProp({QStringLiteral("elapsed"), QStringLiteral("wall"), QStringLiteral("both")},
                                                      QStringLiteral("Time columns: seconds from the capture start (default), wall-clock time, or both."))},
                    {QStringLiteral("raw"), prop(QStringLiteral("boolean"), QStringLiteral("Also write the stored raw number (default false)."))},
                    {QStringLiteral("separator"), enumProp({QStringLiteral(","), QStringLiteral(";"), QStringLiteral("tab")},
                                                           QStringLiteral("Field separator (default \",\")."))},
                    {QStringLiteral("decimal"), enumProp({QStringLiteral("."), QStringLiteral(",")}, QStringLiteral("Decimal mark (default \".\"); must differ from the separator."))},
                    {QStringLiteral("bom"), prop(QStringLiteral("boolean"), QStringLiteral("Start the UTF-8 file with a byte order mark, for Excel (default false)."))}},
        {QStringLiteral("signals"), QStringLiteral("path")}));

    const QString kArchiveTime = QStringLiteral(
        "Times are integer microseconds (us) from the start of the first part, reception (PC) time; the detailed tools use "
        "device time, which differs from it by the delivery delay (usually milliseconds). ");

    tools.append(makeTool(
        QStringLiteral("archive_overview"),
        QStringLiteral("Overview of a large archive opened by parts (weeks or months of recording split into files, with an "
                       "index file next to each), without decoding data: duration_us, start_wall (local wall-clock time of "
                       "the axis zero), parts (path, start_us, end_us, indexed, damaged; a part without an index is decoded "
                       "from the end of the nearest indexed part when a window is loaded), gaps between parts (no recording), "
                       "devices (name, origin, packet counters for the whole archive, restarts and their times, receive "
                       "spans), the number of signals and marks, the capture note, summary_resolution_us (finest resolution "
                       "of archive_summary) and loaded_window (the interval loaded by load_window, null if none). Long lists "
                       "show the latest %1 items with a *_total count. Use archive_summary for statistics over long periods "
                       "and load_window before the detailed tools. ")
                .arg(kOverviewLimit)
            + kArchiveTime,
        QJsonObject()));

    tools.append(makeTool(
        QStringLiteral("archive_summary"),
        QStringLiteral("Statistics over any period of a large archive opened by parts, from the per-minute summaries in the "
                       "part indexes: no data is decoded, so periods of days or months are fine. Per signal: changes (stored "
                       "value changes), min and max of the changed values (\"number\" scaled, \"text\" formatted; not for "
                       "text signals) and last - the value at the end of the period or bucket (known=false if the signal had "
                       "no value yet). Per device: packets, lost_packets, duplicates, undecoded. Without resolution_us the "
                       "period is one total; with it the period is split into buckets of resolution_us (rounded up to a "
                       "multiple of summary_resolution_us), at most `limit` buckets. Bucket edges lie on the archive axis at "
                       "multiples of the resolution and each index minute counts where its middle falls, so edges are exact "
                       "to half a minute; from_us/to_us in the answer show the period actually covered. covered=false marks "
                       "buckets without indexed data (a gap between parts or a part without index). The min/max of a bucket "
                       "does not include the value carried in from before it (that is `last` of the previous bucket). ")
            + kArchiveTime + QStringLiteral("Both interval ends are inclusive."),
        QJsonObject{{QStringLiteral("signals"), arrayProp(QStringLiteral("Signal paths."), kMaxSignals)},
                    {QStringLiteral("devices"), arrayProp(QStringLiteral("Device names."), kMaxSignals)},
                    {QStringLiteral("from_us"), timeProp(QStringLiteral("Start of the period, us. Default: beginning of the archive."))},
                    {QStringLiteral("to_us"), timeProp(QStringLiteral("End of the period, us. Default: end of the archive."))},
                    {QStringLiteral("resolution_us"), timeProp(QStringLiteral("Bucket length, us. Default: one total for the whole period."))},
                    {QStringLiteral("limit"), limitProp(200, 2000, QStringLiteral("buckets per signal or device"))}}));

    tools.append(makeTool(
        QStringLiteral("load_window"),
        QStringLiteral("Load a detailed interval of a large archive opened by parts for the detailed tools (list_signals, "
                       "value_at, changes, timeline, find, durations, stats, export_csv); the previous window is replaced. "
                       "Decoding starts at the index checkpoint at most a minute before from_us, so loading takes time "
                       "proportional to the interval length. The detailed tools then see only this window: their intervals "
                       "default to it and must lie inside it. Returns from_us, to_us, exact (false if values carried in from "
                       "earlier parts are unknown, see note), signals, samples, decoded_bytes, load_ms and max_window_us "
                       "(the longest window that can be loaded). ")
            + kArchiveTime + QStringLiteral("Both interval ends are inclusive."),
        QJsonObject{{QStringLiteral("from_us"), timeProp(QStringLiteral("Start of the window, us."))},
                    {QStringLiteral("to_us"), timeProp(QStringLiteral("End of the window, us."))}},
        {QStringLiteral("from_us"), QStringLiteral("to_us")}));

    return tools;
}

const QJsonArray &toolList()
{
    static const QJsonArray tools = buildTools();

    return tools;
}

/* ---------- разбор аргументов ---------- */

class Args
{
public:
    explicit Args(const QJsonObject &object) : m_object(object) {}

    bool has(const QString &key) const
    {
        const QJsonValue v = m_object.value(key);

        return !v.isUndefined() && !v.isNull();
    }

    QString string(const QString &key) const
    {
        const QJsonValue v = m_object.value(key);

        if (!v.isString()) {
            fail(QStringLiteral("Argument '%1' is required and must be a string.").arg(key));
        }

        return v.toString();
    }

    QString string(const QString &key, const QString &def) const
    {
        return has(key) ? string(key) : def;
    }

    qint64 integer(const QString &key) const
    {
        const QJsonValue v = m_object.value(key);

        if (!v.isDouble()) {
            fail(QStringLiteral("Argument '%1' is required and must be an integer.").arg(key));
        }

        const double d = v.toDouble();

        if (!std::isfinite(d) || d != std::floor(d) || std::fabs(d) > kMaxArg) {
            fail(QStringLiteral("Argument '%1' must be an integer within +-9e15.").arg(key));
        }

        return static_cast<qint64>(d);
    }

    qint64 integer(const QString &key, const qint64 def) const
    {
        return has(key) ? integer(key) : def;
    }

    /* Целое в пределах [min, max]; за пределами - ошибка. */
    qint64 bounded(const QString &key, const qint64 def, const qint64 min, const qint64 max) const
    {
        const qint64 v = integer(key, def);

        if (v < min || v > max) {
            fail(QStringLiteral("Argument '%1' must be between %2 and %3.").arg(key).arg(min).arg(max));
        }

        return v;
    }

    /* Число записей: не меньше 1; больше потолка - потолок (выдача жёстко ограничена). */
    int count(const QString &key, const qint64 def, const qint64 max) const
    {
        const qint64 v = integer(key, def);

        if (v < 1) {
            fail(QStringLiteral("Argument '%1' must be at least 1.").arg(key));
        }

        return static_cast<int>(qMin(v, max));
    }

    int limit(const qint64 def, const qint64 max) const { return count(QStringLiteral("limit"), def, max); }

    int offset() const
    {
        return static_cast<int>(bounded(QStringLiteral("offset"), 0, 0, 1000000000));
    }

    bool boolean(const QString &key, const bool def) const
    {
        if (!has(key)) {
            return def;
        }

        const QJsonValue v = m_object.value(key);

        if (!v.isBool()) {
            fail(QStringLiteral("Argument '%1' must be a boolean.").arg(key));
        }

        return v.toBool();
    }

    QStringList strings(const QString &key, const int max) const
    {
        const QJsonValue v = m_object.value(key);

        if (!v.isArray()) {
            fail(QStringLiteral("Argument '%1' is required and must be an array of strings.").arg(key));
        }

        QStringList list;

        for (const QJsonValue item : v.toArray()) {
            if (!item.isString()) {
                fail(QStringLiteral("Argument '%1' must contain only strings.").arg(key));
            }

            list.append(item.toString());
        }

        if (list.isEmpty()) {
            fail(QStringLiteral("Argument '%1' must not be empty.").arg(key));
        }

        if (list.size() > max) {
            fail(QStringLiteral("Argument '%1' has too many items (at most %2).").arg(key).arg(max));
        }

        return list;
    }

    QJsonValue value(const QString &key) const { return m_object.value(key); }

private:
    QJsonObject m_object;
};

/* Интервал [from, to] из аргументов from_us / to_us; не заданные границы - без ограничения. */
struct Window {
    TimeUs from = kTimeMin;
    TimeUs to = kTimeMax;
};

Window readWindow(const Args &a, const bool required = false)
{
    Window w;

    if (required) {
        w.from = a.integer(QStringLiteral("from_us"));
        w.to = a.integer(QStringLiteral("to_us"));
    } else {
        w.from = a.integer(QStringLiteral("from_us"), kTimeMin);
        w.to = a.integer(QStringLiteral("to_us"), kTimeMax);
    }

    if (w.from > w.to) {
        fail(QStringLiteral("from_us must not be greater than to_us."));
    }

    return w;
}

/* ---------- чтение сигнала ---------- */

/* Сигнал вместе с интервалами приёма его устройства и читателем истории. */
struct Sig {
    const SignalInfo &info;
    QVector<AxisSpan> spans;
    TraceReader reader;

    Sig(const Registry &registry, const int id)
        : info(registry.signal(id)),
          spans(axisSpans(registry.device(registry.group(info.group).device).clock, TimeMode::Device, registry.now(),
                          kHoldUs)),
          reader(info.series, registry.device(registry.group(info.group).device).clock, TimeMode::Device)
    {
    }

    int size() const { return reader.size(); }

    /* Первый отсчёт со временем > t. */
    int upper(const TimeUs t) const { return reader.lowerBound(t + 1); }

    /* Конец приёма эпохи, false - интервала с такой эпохой нет. */
    bool epochEnd(const quint32 epoch, TimeUs &end) const
    {
        for (int i = spans.size() - 1; i >= 0; i--) {
            if (spans[i].epoch == epoch) {
                end = spans[i].end;

                return true;
            }
        }

        return false;
    }

    /* До какого момента держится значение отсчёта i (правила - в core/trace.h). */
    TimeUs holdEnd(const int i) const
    {
        const quint32 epoch = reader.epochAt(i);

        if (i + 1 < size() && reader.epochAt(i + 1) == epoch) {
            return reader.timeAt(i + 1);
        }

        TimeUs end = 0;

        return epochEnd(epoch, end) ? end : reader.timeAt(i);
    }

    /* Этот и соседний отсчёты - одно непрерывное значение (та же эпоха и то же значение). */
    bool joined(const int i) const
    {
        return reader.valueAt(i) == reader.valueAt(i + 1) && reader.epochAt(i) == reader.epochAt(i + 1);
    }

    /* Эта эпоха - последняя из принятых. */
    bool lastEpoch(const quint32 epoch) const { return spans.isEmpty() || spans.last().epoch == epoch; }
};

/* Непрерывное пребывание в одном значении: отсчёты first..last, повторяющие значение после разрывов приёма, склеены. */
struct Stay {
    int first = 0;
    int last = 0;
    TimeUs start = 0;
    TimeUs end = 0;
    qint64 value = 0;
};

Stay stayAround(const Sig &sig, const int i)
{
    Stay s;

    s.first = s.last = i;

    while (s.first > 0 && sig.joined(s.first - 1)) {
        s.first--;
    }

    while (s.last + 1 < sig.size() && sig.joined(s.last)) {
        s.last++;
    }

    s.start = sig.reader.timeAt(s.first);
    s.end = sig.holdEnd(s.last);
    s.value = sig.reader.valueAt(i);

    return s;
}

/* Пребывания, задевающие окно, по возрастанию, обрезанные окном; пустые пропускаются. */
template<typename F>
void forEachStay(const Sig &sig, const Window &w, F &&fn)
{
    int i = qMax(0, sig.reader.lowerBound(w.from) - 1);

    while (i < sig.size()) {
        const Stay s = stayAround(sig, i);

        i = s.last + 1;

        if (s.start > w.to) {
            break;
        }

        const TimeUs start = qMax(s.start, w.from);
        const TimeUs end = qMin(s.end, w.to);

        if (end > start) {
            fn(start, end, s.value);
        }
    }
}

/* ---------- значения в JSON ---------- */

QJsonValue rawValue(const SignalInfo &s, const qint64 v)
{
    switch (s.kind) {
    case ValueKind::Float:
        return QJsonValue(decodeDouble(v));
    case ValueKind::Unsigned:
        return (v >= 0) ? QJsonValue(v) : QJsonValue(static_cast<double>(static_cast<quint64>(v)));
    default:
        break;
    }

    return QJsonValue(v);
}

/* value (сырое число, кроме строк), number (если есть масштаб) и text. */
void putValue(QJsonObject &o, const SignalInfo &s, const qint64 v)
{
    if (s.kind != ValueKind::Text) {
        o.insert(QStringLiteral("value"), rawValue(s, v));
    }

    if (s.scaled() && numeric(s.kind)) {
        o.insert(QStringLiteral("number"), Registry::toNumber(s, v));
    }

    o.insert(QStringLiteral("text"), Registry::formatValue(s, v));
}

QJsonObject valueObject(const SignalInfo &s, const qint64 v)
{
    QJsonObject o;

    putValue(o, s, v);

    return o;
}

/* ---------- условие для find ---------- */

struct Condition {
    enum class Op {
        Eq,
        Ne,
        Lt,
        Le,
        Gt,
        Ge,
        Contains,
    };

    const SignalInfo *signal = nullptr;
    Op op = Op::Eq;
    double number = 0.0;
    QString text;
    bool textual = false;

    bool test(const qint64 v) const
    {
        if (textual) {
            const QString s = signal->texts ? signal->texts->at(v) : QString();

            switch (op) {
            case Op::Eq:
                return s == text;
            case Op::Ne:
                return s != text;
            case Op::Contains:
                return s.contains(text, Qt::CaseInsensitive);
            default:
                return false;
            }
        }

        const double n = Registry::toNumber(*signal, v);

        switch (op) {
        case Op::Eq:
            return n == number;
        case Op::Ne:
            return n != number;
        case Op::Lt:
            return n < number;
        case Op::Le:
            return n <= number;
        case Op::Gt:
            return n > number;
        case Op::Ge:
            return n >= number;
        case Op::Contains:
            return false;
        }

        return false;
    }
};

Condition readCondition(const SignalInfo &s, const QString &opName, const QJsonValue &v)
{
    static const QHash<QString, Condition::Op> ops = {
        {QStringLiteral("eq"), Condition::Op::Eq}, {QStringLiteral("ne"), Condition::Op::Ne},
        {QStringLiteral("lt"), Condition::Op::Lt}, {QStringLiteral("le"), Condition::Op::Le},
        {QStringLiteral("gt"), Condition::Op::Gt}, {QStringLiteral("ge"), Condition::Op::Ge},
        {QStringLiteral("contains"), Condition::Op::Contains},
    };

    const auto it = ops.constFind(opName);

    if (it == ops.constEnd()) {
        fail(QStringLiteral("Unknown op '%1'. Use eq, ne, lt, le, gt, ge or contains.").arg(opName));
    }

    Condition c;

    c.signal = &s;
    c.op = it.value();

    if (s.kind == ValueKind::Text) {
        if (c.op != Condition::Op::Eq && c.op != Condition::Op::Ne && c.op != Condition::Op::Contains) {
            fail(QStringLiteral("Text signal '%1' supports only eq, ne and contains.").arg(s.path));
        }

        if (!v.isString()) {
            fail(QStringLiteral("Argument 'value' must be a string for text signal '%1'.").arg(s.path));
        }

        c.textual = true;
        c.text = v.toString();

        return c;
    }

    if (c.op == Condition::Op::Contains) {
        fail(QStringLiteral("Op 'contains' works only for text signals; '%1' is %2.").arg(s.path, kindName(s.kind)));
    }

    if (s.kind == ValueKind::Enum && v.isString()) {
        if (c.op != Condition::Op::Eq && c.op != Condition::Op::Ne) {
            fail(QStringLiteral("An enum value name works only with eq and ne; use the raw code for ordering."));
        }

        const QString name = v.toString();
        QStringList known;

        if (s.dict) {
            for (auto n = s.dict->names.constBegin(); n != s.dict->names.constEnd(); ++n) {
                if (n.value().compare(name, Qt::CaseInsensitive) == 0) {
                    c.number = static_cast<double>(n.key());

                    return c;
                }

                known.append(n.value());
            }
        }

        known.sort();

        if (known.size() > 20) {
            known = known.mid(0, 20) << QStringLiteral("...");
        }

        fail(QStringLiteral("Signal '%1' has no enum value named '%2'. Known names: %3.").arg(s.path, name, known.join(QStringLiteral(", "))));
    }

    if (v.isBool()) {
        c.number = v.toBool() ? 1.0 : 0.0;
    } else if (v.isDouble()) {
        c.number = v.toDouble();
    } else {
        fail(QStringLiteral("Argument 'value' must be a number%1 for signal '%2'.")
                 .arg(s.kind == ValueKind::Enum ? QStringLiteral(" or an enum value name") : QString(), s.path));
    }

    return c;
}

/* ---------- метки ---------- */

QJsonObject markJson(const Mark &m)
{
    QJsonObject o{{QStringLiteral("id"), m.id},
                  {QStringLiteral("kind"), m.interval ? QStringLiteral("interval") : QStringLiteral("point")},
                  {QStringLiteral("start_us"), m.start},
                  {QStringLiteral("end_us"), m.end},
                  {QStringLiteral("duration_us"), m.duration()},
                  {QStringLiteral("text"), m.text},
                  {QStringLiteral("author"), markAuthorName(m.author)}};

    if (!m.signal.isEmpty()) {
        o.insert(QStringLiteral("signal"), m.signal);
    }

    return o;
}

/* ---------- инструменты ---------- */

struct Context {
    const Registry &registry;
    MarkStore &marks;
    CaptureQuery *owner;
    const ArchiveReader *archive = nullptr; // архив по участкам, если есть

    int signalId(const QString &path) const
    {
        const int id = registry.findSignal(path);

        if (id < 0) {
            fail(QStringLiteral("Unknown signal '%1'. Use list_signals (with filter) to find valid paths.").arg(path));
        }

        return id;
    }
};

QJsonValue nullable(const bool isNull, const qint64 v)
{
    return isNull ? QJsonValue(QJsonValue::Null) : QJsonValue(v);
}

QJsonObject captureInfo(const Context &c)
{
    const Registry &r = c.registry;
    QJsonArray devices;

    for (int d = 0; d < r.deviceCount(); d++) {
        const DeviceInfo &dev = r.device(d);
        const QVector<AxisSpan> spans = axisSpans(dev.clock, TimeMode::Device, r.now(), kHoldUs);
        QJsonArray spanList;
        int signalCount = 0;

        for (const int g : dev.groupIds) {
            signalCount += r.group(g).signalIds.size();
        }

        for (int i = qMax(0, spans.size() - kSpanLimit); i < spans.size(); i++) {
            spanList.append(QJsonObject{{QStringLiteral("start_us"), spans[i].start},
                                        {QStringLiteral("end_us"), spans[i].end},
                                        {QStringLiteral("epoch"), static_cast<qint64>(spans[i].epoch)}});
        }

        devices.append(QJsonObject{{QStringLiteral("name"), dev.name},
                                   {QStringLiteral("origin"), dev.origin},
                                   {QStringLiteral("groups"), dev.groupIds.size()},
                                   {QStringLiteral("signals"), signalCount},
                                   {QStringLiteral("packets"), static_cast<qint64>(dev.stats.packets)},
                                   {QStringLiteral("lost_packets"), static_cast<qint64>(dev.stats.lostPackets)},
                                   {QStringLiteral("duplicates"), static_cast<qint64>(dev.stats.duplicates)},
                                   {QStringLiteral("undecoded"), static_cast<qint64>(dev.stats.undecoded)},
                                   {QStringLiteral("restarts"), static_cast<qint64>(dev.clock.restarts())},
                                   {QStringLiteral("receive_spans"), spanList},
                                   {QStringLiteral("receive_spans_total"), spans.size()},
                                   {QStringLiteral("receive_spans_truncated"), spans.size() > kSpanLimit}});
    }

    QJsonArray files;

    for (const CaptureQuery::File &file : c.owner->files()) {
        files.append(QJsonObject{{QStringLiteral("path"), file.path},
                                 {QStringLiteral("start_us"), file.startUs},
                                 {QStringLiteral("end_us"), file.endUs},
                                 {QStringLiteral("damaged"), file.damaged}});
    }

    return QJsonObject{{QStringLiteral("duration_us"), r.now()},
                       {QStringLiteral("capturing"), r.clockRunning()},
                       {QStringLiteral("note"), c.marks.note()},
                       {QStringLiteral("marks"), c.marks.marks().size()},
                       {QStringLiteral("files"), files},
                       {QStringLiteral("devices"), devices},
                       {QStringLiteral("history_samples"), static_cast<qint64>(r.historySize())},
                       {QStringLiteral("history_trimmed"), static_cast<qint64>(r.historyTrimmed())}};
}

QJsonObject listSignals(const Context &c, const Args &a)
{
    const QString filter = a.string(QStringLiteral("filter"), QString());
    const int limit = a.limit(200, 2000);
    const int offset = a.offset();
    QJsonArray items;
    int total = 0;

    for (int id = 0; id < c.registry.signalCount(); id++) {
        const SignalInfo &s = c.registry.signal(id);

        if (!filter.isEmpty() && !s.path.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }

        total++;

        if (total <= offset || items.size() >= limit) {
            continue;
        }

        QJsonObject o{{QStringLiteral("path"), s.path},
                      {QStringLiteral("kind"), kindName(s.kind)},
                      {QStringLiteral("bits"), s.bitWidth},
                      {QStringLiteral("samples"), s.series.size()}};

        if (!s.unit.isEmpty()) {
            o.insert(QStringLiteral("unit"), s.unit);
        }

        if (s.scaled()) {
            o.insert(QStringLiteral("scale"), s.scale);
            o.insert(QStringLiteral("offset"), s.offset);
        }

        if (s.kind == ValueKind::Enum && s.dict) {
            QList<qint64> codes = s.dict->names.keys();
            QJsonObject values;

            std::sort(codes.begin(), codes.end());

            for (int i = 0; i < codes.size() && i < kEnumDictLimit; i++) {
                values.insert(QString::number(codes[i]), s.dict->names.value(codes[i]));
            }

            o.insert(QStringLiteral("values"), values);

            if (codes.size() > kEnumDictLimit) {
                o.insert(QStringLiteral("values_total"), codes.size());
            }
        }

        if (!s.series.isEmpty()) {
            const Sig sig(c.registry, id);

            o.insert(QStringLiteral("first_sample_us"), sig.reader.timeAt(0));
            o.insert(QStringLiteral("last_sample_us"), sig.reader.timeAt(sig.size() - 1));
        }

        items.append(o);
    }

    QJsonObject result{{QStringLiteral("total"), total},
                       {QStringLiteral("offset"), offset},
                       {QStringLiteral("truncated"), offset + items.size() < total},
                       {QStringLiteral("signals"), items}};

    if (offset + items.size() < total) {
        result.insert(QStringLiteral("next_offset"), offset + items.size());
    }

    return result;
}

QJsonObject valueAt(const Context &c, const Args &a)
{
    const QStringList paths = a.strings(QStringLiteral("signals"), kMaxSignals);
    const TimeUs t = a.integer(QStringLiteral("time_us"));
    QJsonArray items;

    for (const QString &path : paths) {
        const Sig sig(c.registry, c.signalId(path));
        QJsonObject o{{QStringLiteral("signal"), path}};
        qint64 value = 0;
        int index = -1;

        if (valueAtTime(sig.reader, sig.spans, t, value, &index)) {
            o.insert(QStringLiteral("known"), true);
            putValue(o, sig.info, value);
            o.insert(QStringLiteral("since_us"), sig.reader.timeAt(index));
        } else {
            o.insert(QStringLiteral("known"), false);
        }

        items.append(o);
    }

    return QJsonObject{{QStringLiteral("time_us"), t}, {QStringLiteral("values"), items}};
}

/* Отсчёты окна: [lo, hi). */
void sampleRange(const Sig &sig, const Window &w, int &lo, int &hi)
{
    lo = sig.reader.lowerBound(w.from);
    hi = (w.to >= kTimeMax) ? sig.size() : sig.upper(w.to);
    hi = qMax(lo, hi);
}

QJsonObject changes(const Context &c, const Args &a)
{
    const Sig sig(c.registry, c.signalId(a.string(QStringLiteral("signal"))));
    const Window w = readWindow(a);
    const int limit = a.limit(200, 2000);
    const int offset = a.offset();
    int lo = 0;
    int hi = 0;

    sampleRange(sig, w, lo, hi);

    const int total = hi - lo;
    QJsonArray items;

    for (int i = lo + offset; i < hi && items.size() < limit; i++) {
        QJsonObject o{{QStringLiteral("t_us"), sig.reader.timeAt(i)}};

        putValue(o, sig.info, sig.reader.valueAt(i));

        if (i > 0 && sig.reader.epochAt(i) != sig.reader.epochAt(i - 1)) {
            o.insert(QStringLiteral("restart"), true);
        }

        items.append(o);
    }

    const bool truncated = offset + items.size() < total;
    QJsonObject result{{QStringLiteral("signal"), sig.info.path},
                       {QStringLiteral("total"), total},
                       {QStringLiteral("offset"), offset},
                       {QStringLiteral("truncated"), truncated},
                       {QStringLiteral("changes"), items}};

    if (truncated) {
        result.insert(QStringLiteral("next_offset"), offset + items.size());
    }

    return result;
}

QJsonObject timeline(const Context &c, const Args &a)
{
    const QStringList paths = a.strings(QStringLiteral("signals"), kMaxSignals);
    const Window w = readWindow(a, true);
    const int limit = a.limit(300, 2000);

    struct Head {
        std::unique_ptr<Sig> sig;
        int next = 0;
        int end = 0;
    };

    std::vector<Head> heads;
    qint64 total = 0;

    for (const QString &path : paths) {
        Head h;

        h.sig = std::make_unique<Sig>(c.registry, c.signalId(path));
        sampleRange(*h.sig, w, h.next, h.end);
        total += h.end - h.next;
        heads.push_back(std::move(h));
    }

    /* Слияние по k указателям: каждый сигнал уже упорядочен, в куче по одному отсчёту от сигнала. */
    using Entry = std::pair<TimeUs, size_t>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> queue;

    for (size_t k = 0; k < heads.size(); k++) {
        if (heads[k].next < heads[k].end) {
            queue.push({heads[k].sig->reader.timeAt(heads[k].next), k});
        }
    }

    QJsonArray events;

    while (!queue.empty() && events.size() < limit) {
        const size_t k = queue.top().second;
        Head &h = heads[k];
        QJsonObject o{{QStringLiteral("t_us"), queue.top().first}, {QStringLiteral("signal"), h.sig->info.path}};

        queue.pop();
        putValue(o, h.sig->info, h.sig->reader.valueAt(h.next));
        events.append(o);
        h.next++;

        if (h.next < h.end) {
            queue.push({h.sig->reader.timeAt(h.next), k});
        }
    }

    return QJsonObject{{QStringLiteral("from_us"), w.from},
                       {QStringLiteral("to_us"), w.to},
                       {QStringLiteral("total"), total},
                       {QStringLiteral("truncated"), events.size() < total},
                       {QStringLiteral("events"), events}};
}

/* Отрезок, на котором условие выполняется непрерывно (возможно, через несколько значений подряд). */
struct Stretch {
    int first = 0;
    int last = 0;
    TimeUs start = 0;
    TimeUs end = 0;
    qint64 value = 0; // значение в начале отрезка
};

QJsonObject find(const Context &c, const Args &a)
{
    const Sig sig(c.registry, c.signalId(a.string(QStringLiteral("signal"))));
    const Condition cond = readCondition(sig.info, a.string(QStringLiteral("op")), a.value(QStringLiteral("value")));
    const Window w = readWindow(a);
    const bool backward = a.boolean(QStringLiteral("backward"), false);
    const int limit = a.limit(50, 500);

    const auto holds = [&](const Stay &s) { return s.end > s.start && cond.test(s.value); };

    /* Соседнее пребывание продолжает отрезок, если стык в стык, в той же эпохе и условие выполняется. */
    const auto extend = [&](Stretch &t) {
        while (t.first > 0) {
            const Stay prev = stayAround(sig, t.first - 1);

            if (!holds(prev) || prev.end != t.start || sig.reader.epochAt(prev.last) != sig.reader.epochAt(t.first)) {
                break;
            }

            t.first = prev.first;
            t.start = prev.start;
            t.value = prev.value;
        }

        while (t.last + 1 < sig.size()) {
            const Stay next = stayAround(sig, t.last + 1);

            if (!holds(next) || next.start != t.end || sig.reader.epochAt(next.first) != sig.reader.epochAt(t.last)) {
                break;
            }

            t.last = next.last;
            t.end = next.end;
        }
    };

    QVector<Stretch> found;
    int i = backward ? ((w.to >= kTimeMax) ? sig.size() : sig.upper(w.to)) - 1 : qMax(0, sig.reader.lowerBound(w.from) - 1);

    while (i >= 0 && i < sig.size() && found.size() <= limit) {
        const Stay s = stayAround(sig, i);

        i = backward ? s.first - 1 : s.last + 1;

        if (!holds(s)) {
            if (!backward && s.start > w.to) {
                break;
            }

            continue;
        }

        Stretch t{s.first, s.last, s.start, s.end, s.value};

        extend(t);
        i = backward ? t.first - 1 : t.last + 1;

        if (backward ? (t.start < w.from) : (t.start > w.to)) {
            break;
        }

        if (t.start >= w.from && t.start <= w.to) {
            found.append(t);
        }
    }

    const bool truncated = found.size() > limit;
    QJsonArray items;

    for (int k = 0; k < found.size() && k < limit; k++) {
        const Stretch &t = found[k];
        QJsonObject o{{QStringLiteral("t_us"), t.start}};

        putValue(o, sig.info, t.value);

        /* Условие держится до конца данных, если отрезок - хвост истории последней эпохи. */
        const bool open = (t.last == sig.size() - 1) && sig.lastEpoch(sig.reader.epochAt(t.last));

        o.insert(QStringLiteral("duration_us"), nullable(open, t.end - t.start));
        items.append(o);
    }

    QJsonObject result{{QStringLiteral("signal"), sig.info.path},
                       {QStringLiteral("backward"), backward},
                       {QStringLiteral("truncated"), truncated},
                       {QStringLiteral("matches"), items}};

    if (truncated) {
        result.insert(QStringLiteral("next_us"), found[limit].start);
    }

    return result;
}

struct StayStat {
    qint64 count = 0;
    TimeUs total = 0;
    TimeUs min = 0;
    TimeUs max = 0;

    void add(const TimeUs d)
    {
        min = (count == 0) ? d : qMin(min, d);
        max = (count == 0) ? d : qMax(max, d);
        total += d;
        count++;
    }

    QJsonObject json() const
    {
        return QJsonObject{{QStringLiteral("count"), count},
                           {QStringLiteral("total_us"), total},
                           {QStringLiteral("min_us"), min},
                           {QStringLiteral("max_us"), max},
                           {QStringLiteral("mean_us"), static_cast<qint64>(std::llround(static_cast<double>(total) / static_cast<double>(count)))}};
    }
};

QJsonObject durations(const Context &c, const Args &a)
{
    const Sig sig(c.registry, c.signalId(a.string(QStringLiteral("signal"))));
    const Window w = readWindow(a);
    const int top = a.count(QStringLiteral("top"), 10, 100);

    struct Long {
        TimeUs start;
        TimeUs duration;
        qint64 value;
    };

    /* Куча на top самых длинных: на вершине самое короткое из них. */
    const auto longer = [](const Long &x, const Long &y) {
        return x.duration != y.duration ? x.duration > y.duration : x.start < y.start;
    };

    StayStat all;
    QHash<qint64, StayStat> byValue;
    bool many = false;
    std::vector<Long> heap;

    forEachStay(sig, w, [&](const TimeUs start, const TimeUs end, const qint64 value) {
        const TimeUs d = end - start;

        all.add(d);

        if (!many) {
            byValue[value].add(d);
            many = byValue.size() > kManyValues;

            if (many) {
                byValue.clear();
            }
        }

        if (static_cast<int>(heap.size()) < top) {
            heap.push_back({start, d, value});
            std::push_heap(heap.begin(), heap.end(), longer);
        } else if (longer(Long{start, d, value}, heap.front())) {
            std::pop_heap(heap.begin(), heap.end(), longer);
            heap.back() = {start, d, value};
            std::push_heap(heap.begin(), heap.end(), longer);
        }
    });

    std::sort(heap.begin(), heap.end(), longer);

    QJsonArray topList;

    for (const Long &l : heap) {
        QJsonObject o{{QStringLiteral("t_us"), l.start}};

        putValue(o, sig.info, l.value);
        o.insert(QStringLiteral("duration_us"), l.duration);
        topList.append(o);
    }

    QJsonObject result{{QStringLiteral("signal"), sig.info.path}, {QStringLiteral("known_us"), all.total}};

    if (all.count > 0) {
        result.insert(QStringLiteral("stays"), all.json());
    } else {
        result.insert(QStringLiteral("stays"), QJsonObject{{QStringLiteral("count"), 0}});
    }

    if (many) {
        result.insert(QStringLiteral("values_omitted"), QStringLiteral("more than 64 distinct values"));
    } else {
        QList<qint64> keys = byValue.keys();

        std::sort(keys.begin(), keys.end(), [&](const qint64 x, const qint64 y) {
            const TimeUs tx = byValue.value(x).total;
            const TimeUs ty = byValue.value(y).total;

            return tx != ty ? tx > ty : x < y;
        });

        QJsonArray values;

        for (const qint64 key : keys) {
            QJsonObject o = valueObject(sig.info, key);
            const QJsonObject stat = byValue.value(key).json();

            for (auto it = stat.constBegin(); it != stat.constEnd(); ++it) {
                o.insert(it.key(), it.value());
            }

            values.append(o);
        }

        result.insert(QStringLiteral("values"), values);
    }

    result.insert(QStringLiteral("top"), topList);

    return result;
}

QJsonObject stats(const Context &c, const Args &a)
{
    const Sig sig(c.registry, c.signalId(a.string(QStringLiteral("signal"))));
    const Window w = readWindow(a);
    const bool isNumber = numeric(sig.info.kind);
    TimeUs known = 0;
    double min = 0.0;
    double max = 0.0;
    double weighted = 0.0;
    TimeUs weight = 0;
    bool any = false;
    QSet<qint64> distinct;
    bool capped = false;

    forEachStay(sig, w, [&](const TimeUs start, const TimeUs end, const qint64 value) {
        const TimeUs d = end - start;

        known += d;

        if (isNumber) {
            const double n = Registry::toNumber(sig.info, value);

            if (std::isnan(n)) {
                return;
            }

            min = any ? qMin(min, n) : n;
            max = any ? qMax(max, n) : n;
            any = true;
            weighted += n * static_cast<double>(d);
            weight += d;
        } else if (!capped) {
            distinct.insert(value);
            capped = distinct.size() >= kDistinctCap;
        }
    });

    int lo = 0;
    int hi = 0;

    sampleRange(sig, w, lo, hi);

    QJsonObject result{{QStringLiteral("signal"), sig.info.path},
                       {QStringLiteral("kind"), kindName(sig.info.kind)},
                       {QStringLiteral("changes"), hi - lo},
                       {QStringLiteral("known_us"), known}};

    if (!sig.info.unit.isEmpty()) {
        result.insert(QStringLiteral("unit"), sig.info.unit);
    }

    if (isNumber && any && weight > 0) {
        result.insert(QStringLiteral("min"), min);
        result.insert(QStringLiteral("max"), max);
        result.insert(QStringLiteral("mean"), weighted / static_cast<double>(weight));
    } else if (isNumber && any) {
        result.insert(QStringLiteral("min"), min);
        result.insert(QStringLiteral("max"), max);
    }

    if (!isNumber) {
        result.insert(QStringLiteral("distinct"), distinct.size());

        if (capped) {
            result.insert(QStringLiteral("distinct_capped"), true);
        }
    }

    return result;
}

QJsonObject listMarks(const Context &c)
{
    QJsonArray items;

    for (const Mark &m : c.marks.marks()) {
        if (items.size() >= kMaxMarks) {
            break;
        }

        items.append(markJson(m));
    }

    return QJsonObject{{QStringLiteral("note"), c.marks.note()},
                       {QStringLiteral("total"), c.marks.marks().size()},
                       {QStringLiteral("truncated"), c.marks.marks().size() > kMaxMarks},
                       {QStringLiteral("marks"), items}};
}

QString markText(const Args &a)
{
    const QString text = a.string(QStringLiteral("text")).trimmed();

    if (text.isEmpty()) {
        fail(QStringLiteral("Argument 'text' must not be empty."));
    }

    if (text.size() > kMaxMarkText) {
        fail(QStringLiteral("Argument 'text' is too long (at most %1 characters).").arg(kMaxMarkText));
    }

    return text;
}

QString markSignal(const Context &c, const Args &a)
{
    const QString path = a.string(QStringLiteral("signal"), QString());

    if (!path.isEmpty()) {
        c.signalId(path);
    }

    return path;
}

QJsonObject addMark(const Context &c, const Args &a)
{
    const QString kind = a.string(QStringLiteral("kind"));
    Mark m;

    if (kind != QLatin1String("point") && kind != QLatin1String("interval")) {
        fail(QStringLiteral("Argument 'kind' must be \"point\" or \"interval\"."));
    }

    m.interval = (kind == QLatin1String("interval"));
    m.start = a.integer(QStringLiteral("start_us"));

    if (m.interval) {
        m.end = a.integer(QStringLiteral("end_us"));

        if (m.end < m.start) {
            fail(QStringLiteral("end_us must not be less than start_us."));
        }
    } else {
        m.end = m.start;
    }

    m.signal = markSignal(c, a);
    m.text = markText(a);
    m.author = MarkAuthor::Agent;

    return QJsonObject{{QStringLiteral("id"), c.marks.add(m)}};
}

/* Метка агента с номером из аргумента id; метка пользователя и несуществующая - ошибка. */
Mark agentMark(const Context &c, const Args &a)
{
    const int id = static_cast<int>(a.bounded(QStringLiteral("id"), a.integer(QStringLiteral("id")), 1, 2000000000));

    const Mark *mark = c.marks.find(id);

    if (!mark) {
        fail(QStringLiteral("No mark with id %1. Use list_marks.").arg(id));
    }

    if (mark->author != MarkAuthor::Agent) {
        fail(QStringLiteral("Mark %1: marks created by the user are read-only.").arg(id));
    }

    return *mark;
}

QJsonObject updateMark(const Context &c, const Args &a)
{
    Mark m = agentMark(c, a);
    const bool hasText = a.has(QStringLiteral("text"));
    const bool hasStart = a.has(QStringLiteral("start_us"));
    const bool hasEnd = a.has(QStringLiteral("end_us"));
    const bool hasSignal = a.has(QStringLiteral("signal"));

    if (!hasText && !hasStart && !hasEnd && !hasSignal) {
        fail(QStringLiteral("Nothing to update: give text, start_us, end_us or signal."));
    }

    if (hasText) {
        m.text = markText(a);
    }

    if (hasSignal) {
        m.signal = markSignal(c, a);
    }

    if (hasEnd && !m.interval) {
        fail(QStringLiteral("Mark %1 is a point and has no end_us; use start_us to move it.").arg(m.id));
    }

    if (hasStart) {
        m.start = a.integer(QStringLiteral("start_us"));
    }

    if (hasEnd) {
        m.end = a.integer(QStringLiteral("end_us"));
    }

    if (m.interval && m.end < m.start) {
        fail(QStringLiteral("end_us must not be less than start_us."));
    }

    if (!m.interval) {
        m.end = m.start;
    }

    c.marks.update(m);

    return markJson(*c.marks.find(m.id));
}

QJsonObject removeMark(const Context &c, const Args &a)
{
    const Mark m = agentMark(c, a);

    c.marks.remove(m.id);

    return QJsonObject{{QStringLiteral("removed"), m.id}};
}

QJsonObject show(const Context &c, const Args &a)
{
    const bool hasTime = a.has(QStringLiteral("time_us"));
    const bool hasFrom = a.has(QStringLiteral("from_us"));
    const bool hasTo = a.has(QStringLiteral("to_us"));
    const bool hasMark = a.has(QStringLiteral("mark_id"));
    TimeUs from = 0;
    TimeUs to = 0;

    if (int(hasTime) + int(hasFrom || hasTo) + int(hasMark) != 1) {
        fail(QStringLiteral("Give exactly one of: time_us; from_us with to_us; mark_id."));
    }

    if (hasTime) {
        from = to = a.integer(QStringLiteral("time_us"));
    } else if (hasMark) {
        const int id = static_cast<int>(a.bounded(QStringLiteral("mark_id"), 0, 1, 2000000000));
        const Mark *mark = c.marks.find(id);

        if (!mark) {
            fail(QStringLiteral("No mark with id %1. Use list_marks.").arg(id));
        }

        from = mark->start;
        to = mark->end;
    } else {
        if (!hasFrom || !hasTo) {
            fail(QStringLiteral("Both from_us and to_us are required for an interval."));
        }

        const Window w = readWindow(a, true);

        from = w.from;
        to = w.to;
    }

    emit c.owner->showRequested(from, to);

    return QJsonObject{{QStringLiteral("shown"), QJsonObject{{QStringLiteral("from_us"), from}, {QStringLiteral("to_us"), to}}}};
}

/* Значение аргумента-перечисления из списка допустимых; не задан - def. */
QString choice(const Args &a, const QString &key, const QStringList &allowed, const QString &def)
{
    const QString v = a.string(key, def);

    if (!allowed.contains(v)) {
        fail(QStringLiteral("Argument '%1' must be one of: %2.").arg(key, allowed.join(QStringLiteral(", "))));
    }

    return v;
}

QJsonObject exportCsvTool(const Context &c, const Args &a)
{
    const QStringList paths = a.strings(QStringLiteral("signals"), kMaxExportSignals);
    const QString path = a.string(QStringLiteral("path"));
    const Window w = readWindow(a);
    CsvExportOptions o;

    /* Относительный путь лёг бы в рабочий каталог unimon, о котором агент ничего не знает. */
    if (!QDir::isAbsolutePath(path)) {
        fail(QStringLiteral("Argument 'path' must be an absolute file path, e.g. \"C:/work/capture.csv\"."));
    }

    /* Только файлы .csv: агент не должен переписывать чужие файлы под видом экспорта. */
    if (!path.endsWith(QStringLiteral(".csv"), Qt::CaseInsensitive)) {
        fail(QStringLiteral("Argument 'path' must end with .csv."));
    }

    if (QFileInfo(path).isDir()) {
        fail(QStringLiteral("'%1' is a directory.").arg(path));
    }

    for (const QString &p : paths) {
        c.signalId(p);
    }

    const QString form = choice(a, QStringLiteral("form"), {QStringLiteral("long"), QStringLiteral("wide")}, QStringLiteral("long"));
    const QString time = choice(a, QStringLiteral("time"), {QStringLiteral("elapsed"), QStringLiteral("wall"), QStringLiteral("both")},
                                QStringLiteral("elapsed"));
    const QString sep = choice(a, QStringLiteral("separator"), {QStringLiteral(","), QStringLiteral(";"), QStringLiteral("tab")},
                               QStringLiteral(","));
    const QString dec = choice(a, QStringLiteral("decimal"), {QStringLiteral("."), QStringLiteral(",")}, QStringLiteral("."));

    if (sep == dec) {
        fail(QStringLiteral("Arguments 'separator' and 'decimal' must differ."));
    }

    o.signalPaths = paths;
    o.from = (w.from <= kTimeMin) ? -CsvExportOptions::kUnbounded : w.from;
    o.to = (w.to >= kTimeMax) ? CsvExportOptions::kUnbounded : w.to;
    o.timeMode = TimeMode::Device;
    o.form = (form == QLatin1String("wide")) ? CsvForm::Wide : CsvForm::Long;
    o.time = (time == QLatin1String("wall")) ? CsvTime::Wall : (time == QLatin1String("both")) ? CsvTime::Both : CsvTime::Elapsed;
    o.raw = a.boolean(QStringLiteral("raw"), false);
    o.separator = (sep == QLatin1String("tab")) ? QChar(QLatin1Char('\t')) : sep.at(0);
    o.decimal = dec.at(0);
    o.bom = a.boolean(QStringLiteral("bom"), false);

    const CsvExportResult r = exportCsvFile(c.registry, o, path);

    if (!r.ok) {
        fail(QStringLiteral("Export to '%1' failed: %2").arg(path, r.error));
    }

    return QJsonObject{{QStringLiteral("path"), QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath())},
                       {QStringLiteral("rows"), r.rows},
                       {QStringLiteral("bytes"), QFileInfo(path).size()},
                       {QStringLiteral("form"), form},
                       {QStringLiteral("signals"), paths.size()}};
}

/* ---------- архив по участкам ---------- */

QString archiveMissing()
{
    return QStringLiteral("No archive opened by parts: archive_overview, archive_summary and load_window work only for a "
                          "large archive opened by parts (unimon_mcp with a folder or --by-parts). Use capture_info and the "
                          "other tools.");
}

QJsonValue windowJson(const ArchiveWindow *w)
{
    if (!w) {
        return QJsonValue(QJsonValue::Null);
    }

    return QJsonObject{{QStringLiteral("from_us"), w->fromUs()}, {QStringLiteral("to_us"), w->toUs() - 1}};
}

/* Последние kOverviewLimit элементов списка и их общее число. */
template <class T, class F>
void putTail(QJsonObject &o, const QString &key, const QVector<T> &list, F &&fn)
{
    QJsonArray items;

    for (int i = qMax(0, list.size() - kOverviewLimit); i < list.size(); i++) {
        items.append(fn(list[i]));
    }

    o.insert(key, items);
    o.insert(key + QStringLiteral("_total"), list.size());
}

QJsonObject archiveOverview(const Context &c, const ArchiveWindow *window, const bool windowed)
{
    const ArchiveReader &r = *c.archive;
    QJsonObject out{{QStringLiteral("by_parts"), windowed},
                    {QStringLiteral("duration_us"), r.durationUs()},
                    {QStringLiteral("start_wall"), QDateTime::fromMSecsSinceEpoch(r.startWallMs()).toString(QStringLiteral("yyyy-MM-dd hh:mm:ss.zzz"))},
                    {QStringLiteral("note"), c.marks.note()},
                    {QStringLiteral("archive_note"), r.note()},
                    {QStringLiteral("marks"), c.marks.marks().size()},
                    {QStringLiteral("signals"), r.signalCount()},
                    {QStringLiteral("summary_resolution_us"), r.bucketUs()},
                    {QStringLiteral("loaded_window"), windowJson(window)}};

    putTail(out, QStringLiteral("parts"), r.parts(), [](const ArchivePart &p) {
        QJsonObject o{{QStringLiteral("path"), QDir::toNativeSeparators(p.capture.path)},
                      {QStringLiteral("start_us"), p.startUs()},
                      {QStringLiteral("end_us"), p.endUs()},
                      {QStringLiteral("indexed"), p.indexed},
                      {QStringLiteral("damaged"), p.capture.damaged}};

        if (!p.problem.isEmpty()) {
            o.insert(QStringLiteral("problem"), p.problem);
        }

        return o;
    });

    putTail(out, QStringLiteral("gaps"), r.gaps(), [](const ArchiveGap &g) {
        return QJsonObject{{QStringLiteral("start_us"), g.startUs}, {QStringLiteral("end_us"), g.endUs}};
    });

    QJsonArray devices;

    for (int d = 0; d < r.deviceCount(); d++) {
        const ArchiveDevice &dev = r.device(d);
        QJsonObject o{{QStringLiteral("name"), dev.name},
                      {QStringLiteral("origin"), dev.origin},
                      {QStringLiteral("packets"), static_cast<qint64>(dev.packets)},
                      {QStringLiteral("lost_packets"), static_cast<qint64>(dev.lostPackets)},
                      {QStringLiteral("duplicates"), static_cast<qint64>(dev.duplicates)},
                      {QStringLiteral("undecoded"), static_cast<qint64>(dev.undecoded)},
                      {QStringLiteral("restarts"), dev.restarts.size()}};

        putTail(o, QStringLiteral("restart_times_us"), dev.restarts, [](const TimeUs t) { return QJsonValue(t); });
        putTail(o, QStringLiteral("receive_spans"), dev.segments, [](const ClockSegment &s) {
            return QJsonObject{{QStringLiteral("start_us"), s.startPc},
                               {QStringLiteral("end_us"), s.endPc},
                               {QStringLiteral("epoch"), static_cast<qint64>(s.epoch)}};
        });
        devices.append(o);
    }

    out.insert(QStringLiteral("devices"), devices);

    return out;
}

/* Значение сводки: число и текст по описанию сигнала архива; у строк - только текст. */
QJsonObject summaryValue(const SignalInfo &s, const qint64 v, const QString &text)
{
    if (s.kind == ValueKind::Text) {
        return QJsonObject{{QStringLiteral("text"), text}};
    }

    return valueObject(s, v);
}

QJsonObject summaryJson(const SignalInfo &s, const SignalSummary &b, const bool withSpan)
{
    QJsonObject o;

    if (withSpan) {
        o.insert(QStringLiteral("start_us"), b.startUs);
        o.insert(QStringLiteral("end_us"), b.endUs - 1);
    }

    o.insert(QStringLiteral("changes"), static_cast<qint64>(b.changes));
    o.insert(QStringLiteral("covered"), b.covered);
    o.insert(QStringLiteral("known"), b.known);

    if (b.hasRange) {
        o.insert(QStringLiteral("min"), summaryValue(s, b.min, QString()));
        o.insert(QStringLiteral("max"), summaryValue(s, b.max, QString()));
    }

    if (b.known) {
        o.insert(QStringLiteral("last"), summaryValue(s, b.last, b.lastText));
    }

    return o;
}

QJsonObject deviceSummaryJson(const DeviceSummary &b, const bool withSpan)
{
    QJsonObject o{{QStringLiteral("packets"), static_cast<qint64>(b.packets)},
                  {QStringLiteral("lost_packets"), static_cast<qint64>(b.lostPackets)},
                  {QStringLiteral("duplicates"), static_cast<qint64>(b.duplicates)},
                  {QStringLiteral("undecoded"), static_cast<qint64>(b.undecoded)},
                  {QStringLiteral("covered"), b.covered}};

    if (withSpan) {
        o.insert(QStringLiteral("start_us"), b.startUs);
        o.insert(QStringLiteral("end_us"), b.endUs - 1);
    }

    return o;
}

qint64 floorDivision(const qint64 a, const qint64 b)
{
    return (a >= 0) ? a / b : -((-a + b - 1) / b);
}

QJsonObject archiveSummary(const Context &c, const Args &a)
{
    const ArchiveReader &r = *c.archive;
    const QStringList paths = a.has(QStringLiteral("signals")) ? a.strings(QStringLiteral("signals"), kMaxSignals) : QStringList();
    const QStringList names = a.has(QStringLiteral("devices")) ? a.strings(QStringLiteral("devices"), kMaxSignals) : QStringList();
    const TimeUs from = a.integer(QStringLiteral("from_us"), 0);
    const TimeUs to = a.integer(QStringLiteral("to_us"), r.durationUs()) + 1;
    const int limit = a.limit(200, 2000);
    const bool split = a.has(QStringLiteral("resolution_us"));
    const TimeUs bucket = r.bucketUs();

    if (paths.isEmpty() && names.isEmpty()) {
        fail(QStringLiteral("Give 'signals' and/or 'devices'."));
    }

    if (from >= to) {
        fail(QStringLiteral("from_us must not be greater than to_us."));
    }

    TimeUs res = bucket;

    if (split) {
        const qint64 wanted = a.integer(QStringLiteral("resolution_us"));

        if (wanted <= 0) {
            fail(QStringLiteral("resolution_us must be positive."));
        }

        res = bucket * ((wanted + bucket - 1) / bucket);

        const qint64 count = -floorDivision(-to, res) - floorDivision(from, res);

        if (count > limit) {
            fail(QStringLiteral("The period needs %1 buckets of %2 us, more than limit %3; use a larger resolution_us (at "
                                "least %4) or a shorter period.")
                     .arg(count)
                     .arg(res)
                     .arg(limit)
                     .arg(bucket * ((to - from) / (static_cast<qint64>(limit) * bucket) + 1)));
        }
    }

    const TimeUs coveredFrom = floorDivision(from, res) * res;
    const TimeUs coveredTo = -floorDivision(-to, res) * res;
    QJsonArray signalList;

    for (const QString &path : paths) {
        const int id = r.findSignal(path);

        if (id < 0) {
            fail(QStringLiteral("Unknown signal '%1'. Use list_signals (with filter) to find valid paths.").arg(path));
        }

        const SignalInfo &s = r.signal(id);
        QJsonObject o{{QStringLiteral("signal"), path}, {QStringLiteral("kind"), kindName(s.kind)}};

        if (!s.unit.isEmpty()) {
            o.insert(QStringLiteral("unit"), s.unit);
        }

        if (split) {
            const QVector<SignalSummary> buckets = r.signalSummary(id, from, to, res);
            QJsonArray list;

            for (const SignalSummary &b : buckets) {
                list.append(summaryJson(s, b, true));
            }

            o.insert(QStringLiteral("total"), summaryJson(s, ArchiveReader::merge(buckets), false));
            o.insert(QStringLiteral("buckets"), list);
        } else {
            o.insert(QStringLiteral("total"), summaryJson(s, r.signalTotal(id, from, to), false));
        }

        signalList.append(o);
    }

    QJsonArray deviceList;

    for (const QString &name : names) {
        const int id = r.findDevice(name);

        if (id < 0) {
            fail(QStringLiteral("Unknown device '%1'. Use archive_overview to see the devices.").arg(name));
        }

        QJsonObject o{{QStringLiteral("device"), name}};

        if (split) {
            const QVector<DeviceSummary> buckets = r.deviceSummary(id, from, to, res);
            QJsonArray list;

            for (const DeviceSummary &b : buckets) {
                list.append(deviceSummaryJson(b, true));
            }

            o.insert(QStringLiteral("total"), deviceSummaryJson(ArchiveReader::merge(buckets), false));
            o.insert(QStringLiteral("buckets"), list);
        } else {
            o.insert(QStringLiteral("total"), deviceSummaryJson(r.deviceTotal(id, from, to), false));
        }

        deviceList.append(o);
    }

    QJsonObject out{{QStringLiteral("from_us"), coveredFrom},
                    {QStringLiteral("to_us"), coveredTo - 1},
                    {QStringLiteral("resolution_us"), split ? QJsonValue(res) : QJsonValue(QJsonValue::Null)}};

    if (!paths.isEmpty()) {
        out.insert(QStringLiteral("signals"), signalList);
    }

    if (!names.isEmpty()) {
        out.insert(QStringLiteral("devices"), deviceList);
    }

    return out;
}

/* list_signals по участкам: сигналы всего архива; отсчёты - из загруженного участка, если он есть. */
QJsonObject listArchiveSignals(const Context &c, const Args &a, const ArchiveWindow *window)
{
    const ArchiveReader &r = *c.archive;
    const QString filter = a.string(QStringLiteral("filter"), QString());
    const int limit = a.limit(200, 2000);
    const int offset = a.offset();
    QJsonArray items;
    int total = 0;

    for (int id = 0; id < r.signalCount(); id++) {
        const SignalInfo &s = r.signal(id);

        if (!filter.isEmpty() && !s.path.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }

        total++;

        if (total <= offset || items.size() >= limit) {
            continue;
        }

        QJsonObject o{{QStringLiteral("path"), s.path}, {QStringLiteral("kind"), kindName(s.kind)}, {QStringLiteral("bits"), s.bitWidth}};

        if (!s.unit.isEmpty()) {
            o.insert(QStringLiteral("unit"), s.unit);
        }

        if (s.scaled()) {
            o.insert(QStringLiteral("scale"), s.scale);
            o.insert(QStringLiteral("offset"), s.offset);
        }

        if (s.kind == ValueKind::Enum && s.dict) {
            QList<qint64> codes = s.dict->names.keys();
            QJsonObject values;

            std::sort(codes.begin(), codes.end());

            for (int i = 0; i < codes.size() && i < kEnumDictLimit; i++) {
                values.insert(QString::number(codes[i]), s.dict->names.value(codes[i]));
            }

            o.insert(QStringLiteral("values"), values);
        }

        const int wid = window ? window->registry().findSignal(s.path) : -1;

        if (wid >= 0 && !window->registry().signal(wid).series.isEmpty()) {
            const Sig sig(window->registry(), wid);
            const int first = qMax(0, sig.reader.lowerBound(window->fromUs()));

            o.insert(QStringLiteral("samples"), qMax(0, sig.size() - first));

            if (first < sig.size()) {
                o.insert(QStringLiteral("first_sample_us"), sig.reader.timeAt(first));
                o.insert(QStringLiteral("last_sample_us"), sig.reader.timeAt(sig.size() - 1));
            }
        }

        items.append(o);
    }

    QJsonObject result{{QStringLiteral("total"), total},
                       {QStringLiteral("offset"), offset},
                       {QStringLiteral("truncated"), offset + items.size() < total},
                       {QStringLiteral("signals"), items},
                       {QStringLiteral("window"), windowJson(window)}};

    if (offset + items.size() < total) {
        result.insert(QStringLiteral("next_offset"), offset + items.size());
    }

    return result;
}

/* Подробные инструменты: по участкам работают на загруженном участке. */
bool detailedTool(const QString &tool)
{
    static const QSet<QString> tools = {QStringLiteral("value_at"), QStringLiteral("changes"),   QStringLiteral("timeline"),
                                        QStringLiteral("find"),     QStringLiteral("durations"), QStringLiteral("stats"),
                                        QStringLiteral("export_csv")};

    return tools.contains(tool);
}

/* Время аргументов - внутри участка; не заданные границы интервала - границы участка. */
QJsonObject clampToWindow(const QString &tool, const QJsonObject &args, const ArchiveWindow &w)
{
    const TimeUs from = w.fromUs();
    const TimeUs to = w.toUs() - 1;
    const Args a(args);
    QJsonObject out = args;
    const auto outside = [&](const qint64 x, const qint64 y) {
        fail(QStringLiteral("The interval [%1, %2] is outside the loaded window [%3, %4]; call load_window to load it first.")
                 .arg(x)
                 .arg(y)
                 .arg(from)
                 .arg(to));
    };

    if (tool == QLatin1String("value_at")) {
        const qint64 t = a.integer(QStringLiteral("time_us"));

        if (t < from || t > to) {
            outside(t, t);
        }

        return out;
    }

    const qint64 x = a.integer(QStringLiteral("from_us"), from);
    const qint64 y = a.integer(QStringLiteral("to_us"), to);

    if (x < from || y > to) {
        outside(x, y);
    }

    out.insert(QStringLiteral("from_us"), x);
    out.insert(QStringLiteral("to_us"), y);

    return out;
}

/* Допустимые имена аргументов инструмента - из его же описания. */
void checkArgNames(const QString &tool, const QJsonObject &args)
{
    for (const QJsonValue t : toolList()) {
        if (t.toObject().value(QStringLiteral("name")).toString() != tool) {
            continue;
        }

        const QJsonObject props = t.toObject().value(QStringLiteral("inputSchema")).toObject().value(QStringLiteral("properties")).toObject();

        for (auto it = args.constBegin(); it != args.constEnd(); ++it) {
            if (!props.contains(it.key())) {
                fail(QStringLiteral("Unknown argument '%1' for tool '%2'. Allowed: %3.")
                         .arg(it.key(), tool, props.keys().join(QStringLiteral(", "))));
            }
        }

        return;
    }
}

} // namespace

CaptureQuery::CaptureQuery(const Registry *registry, MarkStore *marks, QObject *parent)
    : QObject(parent), m_registry(registry), m_marks(marks)
{
}

CaptureQuery::~CaptureQuery() = default;

void CaptureQuery::setArchive(std::shared_ptr<const ArchiveReader> archive, const bool windowed)
{
    m_archive = std::move(archive);
    m_windowed = windowed;
    m_window.reset();
}

QJsonArray CaptureQuery::tools()
{
    return toolList();
}

QJsonObject CaptureQuery::call(const QString &tool, const QJsonObject &args, QString *error)
{
    QString local;
    QString &err = error ? *error : local;

    err.clear();

    if (!m_blocked.isEmpty()) {
        err = m_blocked;

        return QJsonObject();
    }

    const bool windowed = isWindowed();
    const Registry &registry = windowed ? (m_window ? m_window->registry() : m_empty) : (m_registry ? *m_registry : m_empty);
    const Context c{registry, *m_marks, this, m_archive.get()};

    try {
        checkArgNames(tool, args);

        /* Архив по участкам. */
        if (tool == QLatin1String("archive_overview") || tool == QLatin1String("archive_summary")
            || tool == QLatin1String("load_window")) {
            if (!m_archive) {
                fail(archiveMissing());
            }

            if (tool == QLatin1String("archive_overview")) {
                return archiveOverview(c, m_window.get(), windowed);
            }

            if (tool == QLatin1String("archive_summary")) {
                return archiveSummary(c, Args(args));
            }

            if (!windowed) {
                fail(QStringLiteral("The whole capture is loaded: the detailed tools already cover all of it, load_window is not needed."));
            }

            const Window w = readWindow(Args(args), true);

            if (w.to - w.from + 1 > m_windowLimit) {
                fail(QStringLiteral("The window is %1 us long, more than max_window_us = %2; load a shorter interval "
                                    "(use archive_summary for long periods).")
                         .arg(w.to - w.from + 1)
                         .arg(m_windowLimit));
            }

            QElapsedTimer timer;
            QString text;

            timer.start();
            m_window.reset();

            std::unique_ptr<ArchiveWindow> loaded = m_archive->loadWindow(w.from, w.to + 1, &text);

            if (!loaded) {
                fail(QStringLiteral("The window was not loaded: %1").arg(text));
            }

            m_window = std::move(loaded);

            const Registry &r = m_window->registry();
            qint64 samples = 0;

            for (int i = 0; i < r.signalCount(); i++) {
                samples += r.signal(i).series.size();
            }

            QJsonObject out{{QStringLiteral("from_us"), m_window->fromUs()},
                            {QStringLiteral("to_us"), m_window->toUs() - 1},
                            {QStringLiteral("exact"), m_window->exact()},
                            {QStringLiteral("signals"), r.signalCount()},
                            {QStringLiteral("samples"), samples},
                            {QStringLiteral("decoded_bytes"), m_window->decodedBytes()},
                            {QStringLiteral("load_ms"), timer.elapsed()},
                            {QStringLiteral("max_window_us"), m_windowLimit}};

            if (!m_window->note().isEmpty()) {
                out.insert(QStringLiteral("note"), m_window->note());
            }

            return out;
        }

        if (windowed && tool == QLatin1String("capture_info")) {
            return archiveOverview(c, m_window.get(), true);
        }

        if (windowed && tool == QLatin1String("list_signals")) {
            return listArchiveSignals(c, Args(args), m_window.get());
        }

        /* По участкам подробные инструменты работают на загруженном участке и только в его пределах. */
        QJsonObject effective = args;

        if (windowed && detailedTool(tool)) {
            if (!m_window) {
                fail(QStringLiteral("No window is loaded. This is a large archive opened by parts: use archive_summary for "
                                    "statistics over long periods and load_window (at most %1 us) to load an interval for "
                                    "the detailed tools.")
                         .arg(m_windowLimit));
            }

            effective = clampToWindow(tool, args, *m_window);
        }

        const Args a(effective);
        QJsonObject result;

        if (tool == QLatin1String("capture_info")) {
            return captureInfo(c);
        }

        if (tool == QLatin1String("list_signals")) {
            return listSignals(c, a);
        }

        if (tool == QLatin1String("value_at")) {
            result = valueAt(c, a);
        }

        if (tool == QLatin1String("changes")) {
            result = changes(c, a);
        }

        if (tool == QLatin1String("timeline")) {
            result = timeline(c, a);
        }

        if (tool == QLatin1String("find")) {
            result = find(c, a);
        }

        if (tool == QLatin1String("durations")) {
            result = durations(c, a);
        }

        if (tool == QLatin1String("stats")) {
            result = stats(c, a);
        }

        if (!result.isEmpty()) {
            if (windowed) {
                result.insert(QStringLiteral("window"), windowJson(m_window.get()));
            }

            return result;
        }

        if (tool == QLatin1String("list_marks")) {
            return listMarks(c);
        }

        if (tool == QLatin1String("add_mark")) {
            return addMark(c, a);
        }

        if (tool == QLatin1String("update_mark")) {
            return updateMark(c, a);
        }

        if (tool == QLatin1String("remove_mark")) {
            return removeMark(c, a);
        }

        if (tool == QLatin1String("show")) {
            return show(c, a);
        }

        if (tool == QLatin1String("export_csv")) {
            result = exportCsvTool(c, a);

            if (windowed) {
                result.insert(QStringLiteral("window"), windowJson(m_window.get()));
            }

            return result;
        }

        QStringList names;

        for (const QJsonValue t : toolList()) {
            names.append(t.toObject().value(QStringLiteral("name")).toString());
        }

        err = QStringLiteral("Unknown tool '%1'. Available tools: %2.").arg(tool, names.join(QStringLiteral(", ")));
    } catch (const ToolError &e) {
        err = e.text;
    }

    return QJsonObject();
}

} // namespace um
