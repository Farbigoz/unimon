#include "unimon/app/workspace.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>

namespace um {

namespace {

const QString kWorkspaceFormat = QStringLiteral("unimon-workspace");
const QString kSessionFormat = QStringLiteral("unimon-session");
const int kSessionVersion = 1;

/* Больше этого double уже не представляет целые микросекунды точно. */
const double kMaxSpanUs = 9007199254740992.0;

QString timeModeName(const TimeMode mode)
{
    return mode == TimeMode::Pc ? QStringLiteral("pc") : QStringLiteral("device");
}

TimeMode timeModeFromName(const QString &name)
{
    if (name == QLatin1String("pc")) {
        return TimeMode::Pc;
    }

    return TimeMode::Device;
}

QString styleName(const TraceStyle style)
{
    switch (style) {
    case TraceStyle::Bit:
        return QStringLiteral("bit");
    case TraceStyle::State:
        return QStringLiteral("state");
    case TraceStyle::Analog:
        return QStringLiteral("analog");
    case TraceStyle::Auto:
        break;
    }

    return QStringLiteral("auto");
}

TraceStyle styleFromName(const QString &name)
{
    if (name == QLatin1String("bit")) {
        return TraceStyle::Bit;
    }

    if (name == QLatin1String("state")) {
        return TraceStyle::State;
    }

    if (name == QLatin1String("analog")) {
        return TraceStyle::Analog;
    }

    return TraceStyle::Auto;
}

QString toBase64(const QByteArray &data)
{
    return QString::fromLatin1(data.toBase64());
}

QByteArray fromBase64(const QJsonValue &value)
{
    return QByteArray::fromBase64(value.toString().toLatin1());
}

QJsonObject plotToJson(const PlotConfig &plot)
{
    QJsonArray traces;

    for (const TraceConfig &trace : plot.traces) {
        QJsonObject t;

        t.insert(QStringLiteral("path"), trace.path);
        t.insert(QStringLiteral("style"), styleName(trace.style));
        t.insert(QStringLiteral("color"), trace.color);

        if (!trace.group.isEmpty()) {
            t.insert(QStringLiteral("group"), trace.group);
        }

        traces.append(t);
    }

    QJsonArray groups;

    for (const GroupConfig &group : plot.groups) {
        QJsonObject g;

        g.insert(QStringLiteral("name"), group.name);
        g.insert(QStringLiteral("collapsed"), group.collapsed);
        groups.append(g);
    }

    QJsonObject o;

    o.insert(QStringLiteral("name"), plot.name);
    o.insert(QStringLiteral("timeMode"), timeModeName(plot.timeMode));
    o.insert(QStringLiteral("axis"), plot.wallClock ? QStringLiteral("wall") : QStringLiteral("elapsed"));
    o.insert(QStringLiteral("spanUs"), static_cast<double>(plot.spanUs));
    o.insert(QStringLiteral("nameWidth"), plot.nameWidth);
    o.insert(QStringLiteral("rowZoom"), plot.rowZoom);
    o.insert(QStringLiteral("traces"), traces);

    if (!groups.isEmpty()) {
        o.insert(QStringLiteral("groups"), groups);
    }

    return o;
}

PlotConfig plotFromJson(const QJsonObject &o)
{
    const PlotConfig defaults;
    PlotConfig plot;

    plot.name = o.value(QStringLiteral("name")).toString();
    plot.timeMode = timeModeFromName(o.value(QStringLiteral("timeMode")).toString());
    plot.wallClock = (o.value(QStringLiteral("axis")).toString() == QLatin1String("wall"));
    plot.spanUs = defaults.spanUs;

    const double nameWidth = o.value(QStringLiteral("nameWidth")).toDouble(defaults.nameWidth);

    plot.nameWidth = (nameWidth >= 1.0 && nameWidth <= 10000.0) ? static_cast<int>(nameWidth) : defaults.nameWidth;

    const double rowZoom = o.value(QStringLiteral("rowZoom")).toDouble(defaults.rowZoom);

    plot.rowZoom = (rowZoom >= 1.0 && rowZoom <= 8.0) ? rowZoom : defaults.rowZoom;

    const QJsonValue span = o.value(QStringLiteral("spanUs"));

    if (span.isDouble()) {
        const double v = span.toDouble();

        if (v > 0.0 && v <= kMaxSpanUs) {
            plot.spanUs = static_cast<TimeUs>(v);
        }
    }

    QSet<QString> groupNames;

    for (const QJsonValue &gv : o.value(QStringLiteral("groups")).toArray()) {
        const QJsonObject g = gv.toObject();
        GroupConfig group;

        group.name = g.value(QStringLiteral("name")).toString().trimmed();
        group.collapsed = g.value(QStringLiteral("collapsed")).toBool(false);

        if (group.name.isEmpty() || groupNames.contains(group.name)) {
            continue;
        }

        groupNames.insert(group.name);
        plot.groups.append(group);
    }

    const QJsonArray traces = o.value(QStringLiteral("traces")).toArray();
    QSet<QString> seen;

    for (const QJsonValue &tv : traces) {
        const QJsonObject t = tv.toObject();
        TraceConfig trace;

        trace.path = t.value(QStringLiteral("path")).toString();

        if (trace.path.isEmpty() || seen.contains(trace.path)) {
            continue;
        }

        seen.insert(trace.path);
        trace.style = styleFromName(t.value(QStringLiteral("style")).toString());

        const double color = t.value(QStringLiteral("color")).toDouble(0.0);

        trace.color = (color >= 0.0 && color <= 2147483647.0) ? static_cast<int>(color) : 0;
        trace.group = t.value(QStringLiteral("group")).toString().trimmed();

        /* Группа, которой нет в списке групп: файл правили руками. Группа заводится в конце списка. */
        if (!trace.group.isEmpty() && !groupNames.contains(trace.group)) {
            GroupConfig group;

            group.name = trace.group;
            groupNames.insert(group.name);
            plot.groups.append(group);
        }

        plot.traces.append(trace);
    }

    return plot;
}

bool writeJson(const QString &path, const QJsonObject &json, QString *error)
{
    QSaveFile file(path);

    if (!file.open(QIODevice::WriteOnly)) {
        if (error) {
            *error = QStringLiteral("Не удалось открыть файл для записи: %1 (%2)").arg(path, file.errorString());
        }

        return false;
    }

    const QByteArray data = QJsonDocument(json).toJson(QJsonDocument::Indented);

    if (file.write(data) != data.size() || !file.commit()) {
        if (error) {
            *error = QStringLiteral("Не удалось записать файл: %1 (%2)").arg(path, file.errorString());
        }

        return false;
    }

    return true;
}

} // namespace

bool operator==(const PlotConfig &a, const PlotConfig &b)
{
    return a.name == b.name && a.timeMode == b.timeMode && a.wallClock == b.wallClock && a.spanUs == b.spanUs
           && a.traces == b.traces && a.groups == b.groups && a.nameWidth == b.nameWidth
           && a.rowZoom == b.rowZoom;
}

bool operator==(const Workspace &a, const Workspace &b)
{
    return a.plots == b.plots && a.current == b.current && a.windowGeometry == b.windowGeometry
           && a.windowState == b.windowState;
}

QJsonObject Workspace::toJson() const
{
    QJsonArray plotArray;

    for (const PlotConfig &plot : plots) {
        plotArray.append(plotToJson(plot));
    }

    QJsonObject o;

    o.insert(QStringLiteral("format"), kWorkspaceFormat);
    o.insert(QStringLiteral("version"), kWorkspaceVersion);
    o.insert(QStringLiteral("current"), current);
    o.insert(QStringLiteral("plots"), plotArray);

    if (!windowGeometry.isEmpty() || !windowState.isEmpty()) {
        QJsonObject window;

        window.insert(QStringLiteral("geometry"), toBase64(windowGeometry));
        window.insert(QStringLiteral("state"), toBase64(windowState));
        o.insert(QStringLiteral("window"), window);
    }

    return o;
}

bool Workspace::fromJson(const QJsonObject &json, Workspace &out, QString *error)
{
    if (json.value(QStringLiteral("format")).toString() != kWorkspaceFormat) {
        if (error) {
            *error = QStringLiteral("Это не файл рабочего пространства unimon.");
        }

        return false;
    }

    // Версия без числа считается первой: формат до её появления был таким же.
    const int version = json.value(QStringLiteral("version")).toInt(1);

    if (version > kWorkspaceVersion) {
        if (error) {
            *error = QStringLiteral("Файл создан более новой версией unimon (формат %1, поддерживается %2).")
                         .arg(version)
                         .arg(kWorkspaceVersion);
        }

        return false;
    }

    const QJsonValue plotsValue = json.value(QStringLiteral("plots"));

    if (!plotsValue.isUndefined() && !plotsValue.isArray()) {
        if (error) {
            *error = QStringLiteral("Некорректный файл: \"plots\" должен быть массивом.");
        }

        return false;
    }

    Workspace ws;

    for (const QJsonValue &pv : plotsValue.toArray()) {
        ws.plots.append(plotFromJson(pv.toObject()));
    }

    const int current = json.value(QStringLiteral("current")).toInt(0);

    ws.current = (current >= 0 && current < ws.plots.size()) ? current : 0;

    const QJsonObject window = json.value(QStringLiteral("window")).toObject();

    ws.windowGeometry = fromBase64(window.value(QStringLiteral("geometry")));
    ws.windowState = fromBase64(window.value(QStringLiteral("state")));
    out = ws;

    return true;
}

bool Workspace::save(const QString &path, QString *error) const
{
    return writeJson(path, toJson(), error);
}

bool Workspace::load(const QString &path, Workspace &out, QString *error)
{
    QFile file(path);

    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = QStringLiteral("Не удалось открыть файл: %1 (%2)").arg(path, file.errorString());
        }

        return false;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);

    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) {
            *error = parseError.error != QJsonParseError::NoError
                         ? QStringLiteral("Файл повреждён: %1").arg(parseError.errorString())
                         : QStringLiteral("Файл повреждён: ожидался объект JSON.");
        }

        return false;
    }

    return fromJson(doc.object(), out, error);
}

bool operator==(const SourceChoice &a, const SourceChoice &b)
{
    return a.udp == b.udp && a.port == b.port && a.adapters == b.adapters && a.serial == b.serial
           && a.reconnect == b.reconnect;
}

bool operator==(const RecordingChoice &a, const RecordingChoice &b)
{
    return a.folder == b.folder && a.path == b.path && a.periodMinutes == b.periodMinutes && a.partMb == b.partMb
           && a.ring == b.ring && a.ringGb == b.ringGb && a.ringDays == b.ringDays && a.minFreeGb == b.minFreeGb;
}

bool operator==(const ExportChoice &a, const ExportChoice &b)
{
    return a.form == b.form && a.time == b.time && a.raw == b.raw && a.separator == b.separator
           && a.decimal == b.decimal && a.bom == b.bom && a.dir == b.dir;
}

void Session::touchRecent(const QString &path)
{
    if (path.isEmpty()) {
        return;
    }

#ifdef Q_OS_WIN
    const Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    const Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif

    for (int i = recentWorkspaces.size() - 1; i >= 0; --i) {
        if (recentWorkspaces.at(i).compare(path, cs) == 0) {
            recentWorkspaces.removeAt(i);
        }
    }

    recentWorkspaces.prepend(path);

    while (recentWorkspaces.size() > kMaxRecent) {
        recentWorkspaces.removeLast();
    }
}

bool Session::save(const QString &path, QString *error) const
{
    QJsonArray recent;

    for (const QString &r : recentWorkspaces) {
        recent.append(r);
    }

    QJsonObject o;

    o.insert(QStringLiteral("format"), kSessionFormat);
    o.insert(QStringLiteral("version"), kSessionVersion);
    o.insert(QStringLiteral("workspace"), workspace.toJson());
    o.insert(QStringLiteral("workspacePath"), workspacePath);
    o.insert(QStringLiteral("recent"), recent);
    o.insert(QStringLiteral("captureDir"), captureDir);
    o.insert(QStringLiteral("workspaceDir"), workspaceDir);
    o.insert(QStringLiteral("theme"), darkTheme ? QStringLiteral("dark") : QStringLiteral("light"));

    QJsonObject src;

    src.insert(QStringLiteral("udp"), sources.udp);
    src.insert(QStringLiteral("port"), sources.port);
    src.insert(QStringLiteral("adapters"), QJsonArray::fromStringList(sources.adapters));

    QJsonArray serial;

    for (const SerialChoice &c : sources.serial) {
        QJsonObject o;

        o.insert(QStringLiteral("port"), c.port);
        o.insert(QStringLiteral("baud"), c.baud);
        o.insert(QStringLiteral("on"), c.on);
        serial.append(o);
    }

    src.insert(QStringLiteral("serial"), serial);
    src.insert(QStringLiteral("reconnect"), sources.reconnect);
    o.insert(QStringLiteral("sources"), src);

    QJsonObject mcp;

    mcp.insert(QStringLiteral("enabled"), mcpEnabled);
    mcp.insert(QStringLiteral("port"), mcpPort);
    o.insert(QStringLiteral("mcp"), mcp);
    o.insert(QStringLiteral("signalSort"), signalSort == NameSort::Ascending    ? QStringLiteral("asc")
                                           : signalSort == NameSort::Descending ? QStringLiteral("desc")
                                                                                : QStringLiteral("schema"));

    QJsonObject ex;

    ex.insert(QStringLiteral("form"), exportChoice.form == CsvForm::Long ? QStringLiteral("long") : QStringLiteral("wide"));
    ex.insert(QStringLiteral("time"), exportChoice.time == CsvTime::Wall   ? QStringLiteral("wall")
                                      : exportChoice.time == CsvTime::Both ? QStringLiteral("both")
                                                                           : QStringLiteral("elapsed"));
    ex.insert(QStringLiteral("raw"), exportChoice.raw);
    ex.insert(QStringLiteral("separator"), QString(exportChoice.separator));
    ex.insert(QStringLiteral("decimal"), QString(exportChoice.decimal));
    ex.insert(QStringLiteral("bom"), exportChoice.bom);
    ex.insert(QStringLiteral("dir"), exportChoice.dir);
    o.insert(QStringLiteral("export"), ex);

    QJsonObject rec;

    rec.insert(QStringLiteral("mode"), recording.folder ? QStringLiteral("folder") : QStringLiteral("temp"));
    rec.insert(QStringLiteral("folder"), recording.path);
    rec.insert(QStringLiteral("periodMin"), recording.periodMinutes);
    rec.insert(QStringLiteral("partMb"), recording.partMb);
    rec.insert(QStringLiteral("limit"), recording.ring ? QStringLiteral("ring") : QStringLiteral("stop"));
    rec.insert(QStringLiteral("ringGb"), recording.ringGb);
    rec.insert(QStringLiteral("ringDays"), recording.ringDays);
    rec.insert(QStringLiteral("minFreeGb"), recording.minFreeGb);
    o.insert(QStringLiteral("recording"), rec);

    const QString dir = QFileInfo(path).absolutePath();

    if (!QDir().mkpath(dir)) {
        if (error) {
            *error = QStringLiteral("Не удалось создать каталог: %1").arg(dir);
        }

        return false;
    }

    return writeJson(path, o, error);
}

bool Session::load(const QString &path, Session &out, QString *error)
{
    QFile file(path);

    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = QStringLiteral("Не удалось открыть файл: %1 (%2)").arg(path, file.errorString());
        }

        return false;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);

    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) {
            *error = QStringLiteral("Файл сеанса повреждён.");
        }

        return false;
    }

    const QJsonObject o = doc.object();

    if (o.value(QStringLiteral("format")).toString() != kSessionFormat) {
        if (error) {
            *error = QStringLiteral("Это не файл сеанса unimon.");
        }

        return false;
    }

    Session s;

    // Испорченное рабочее пространство не должно стоить пользователю остальных настроек.
    if (!Workspace::fromJson(o.value(QStringLiteral("workspace")).toObject(), s.workspace)) {
        s.workspace = Workspace();
    }

    s.workspacePath = o.value(QStringLiteral("workspacePath")).toString();
    s.captureDir = o.value(QStringLiteral("captureDir")).toString();
    s.workspaceDir = o.value(QStringLiteral("workspaceDir")).toString();

    for (const QJsonValue &rv : o.value(QStringLiteral("recent")).toArray()) {
        const QString r = rv.toString();

        if (!r.isEmpty()) {
            s.recentWorkspaces.append(r);
        }
    }

    /* Старые файлы без этих ключей читаются: остаются значения по умолчанию. */
    s.darkTheme = o.value(QStringLiteral("theme")).toString() != QLatin1String("light");

    const QJsonObject mcp = o.value(QStringLiteral("mcp")).toObject();
    const int mcpPort = mcp.value(QStringLiteral("port")).toInt(s.mcpPort);

    s.mcpEnabled = mcp.value(QStringLiteral("enabled")).toBool(false);
    s.mcpPort = (mcpPort >= 1 && mcpPort <= 65535) ? mcpPort : s.mcpPort;

    const QString signalSort = o.value(QStringLiteral("signalSort")).toString();

    s.signalSort = (signalSort == QLatin1String("asc"))    ? NameSort::Ascending
                   : (signalSort == QLatin1String("desc")) ? NameSort::Descending
                                                           : NameSort::Schema;

    /* Выбор экспорта: незнакомые значения - испорченный файл, остаётся выбор по умолчанию. */
    const QJsonObject ex = o.value(QStringLiteral("export")).toObject();
    const QString form = ex.value(QStringLiteral("form")).toString();
    const QString time = ex.value(QStringLiteral("time")).toString();
    const QString separator = ex.value(QStringLiteral("separator")).toString();
    const QString decimal = ex.value(QStringLiteral("decimal")).toString();

    s.exportChoice.form = (form == QLatin1String("long")) ? CsvForm::Long : CsvForm::Wide;
    s.exportChoice.time = (time == QLatin1String("wall"))   ? CsvTime::Wall
                          : (time == QLatin1String("both")) ? CsvTime::Both
                                                            : CsvTime::Elapsed;
    s.exportChoice.raw = ex.value(QStringLiteral("raw")).toBool(false);
    s.exportChoice.bom = ex.value(QStringLiteral("bom")).toBool(true);
    s.exportChoice.dir = ex.value(QStringLiteral("dir")).toString();

    if (separator.size() == 1 && QStringLiteral(";,\t").contains(separator) && decimal.size() == 1
        && QStringLiteral(",.").contains(decimal) && separator != decimal) {
        s.exportChoice.separator = separator.at(0);
        s.exportChoice.decimal = decimal.at(0);
    }

    /* Куда писать захват: число вне разумного - испорченный файл, остаётся значение по умолчанию. */
    const QJsonObject rec = o.value(QStringLiteral("recording")).toObject();
    const auto number = [&rec](const char *key, const int fallback, const int min, const int max) {
        const int value = rec.value(QLatin1String(key)).toInt(fallback);

        return (value >= min && value <= max) ? value : fallback;
    };

    s.recording.folder = rec.value(QStringLiteral("mode")).toString() == QLatin1String("folder");
    s.recording.path = rec.value(QStringLiteral("folder")).toString();
    s.recording.periodMinutes = number("periodMin", s.recording.periodMinutes, 1, 24 * 60);
    s.recording.partMb = number("partMb", s.recording.partMb, kMinPartMb, kMaxPartMb);
    s.recording.ring = rec.value(QStringLiteral("limit")).toString() == QLatin1String("ring");
    s.recording.ringGb = number("ringGb", s.recording.ringGb, 0, kMaxRingGb);
    s.recording.ringDays = number("ringDays", s.recording.ringDays, 0, kMaxRingDays);
    s.recording.minFreeGb = number("minFreeGb", s.recording.minFreeGb, kMinFreeGbMin, kMinFreeGbMax);

    /* Папка без пути - писать некуда: временный файл. */
    if (s.recording.path.isEmpty()) {
        s.recording.folder = false;
    }

    const QJsonObject src = o.value(QStringLiteral("sources")).toObject();

    s.sources.udp = src.value(QStringLiteral("udp")).toBool(s.sources.udp);

    const int port = src.value(QStringLiteral("port")).toInt(s.sources.port);

    /* Порт вне диапазона - испорченный файл: берём порт по умолчанию. */
    s.sources.port = (port >= 1 && port <= 65535) ? port : s.sources.port;

    for (const QJsonValue &av : src.value(QStringLiteral("adapters")).toArray()) {
        const QString id = av.toString();

        if (!id.isEmpty() && !s.sources.adapters.contains(id)) {
            s.sources.adapters.append(id);
        }
    }

    s.sources.reconnect = src.value(QStringLiteral("reconnect")).toBool(false);

    QStringList seenPorts;

    for (const QJsonValue &sv : src.value(QStringLiteral("serial")).toArray()) {
        const QJsonObject so = sv.toObject();
        SerialChoice c;

        c.port = so.value(QStringLiteral("port")).toString();
        c.on = so.value(QStringLiteral("on")).toBool(false);

        const int baud = so.value(QStringLiteral("baud")).toInt(kDefaultBaud);

        /* Скорость вне разумного - испорченный файл: берём обычную. */
        c.baud = (baud >= kMinBaud && baud <= kMaxBaud) ? baud : kDefaultBaud;

        if (!c.port.isEmpty() && !seenPorts.contains(c.port)) {
            seenPorts.append(c.port);
            s.sources.serial.append(c);
        }
    }

    out = s;

    return true;
}

QString Session::defaultPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + QStringLiteral("/session.json");
}

} // namespace um
