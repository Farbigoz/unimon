#include "unimon/app/workspace.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

using namespace um;

namespace {

TraceConfig trace(const QString &path, const TraceStyle style = TraceStyle::Auto, const int color = 0)
{
    TraceConfig t;

    t.path = path;
    t.style = style;
    t.color = color;

    return t;
}

Workspace sample()
{
    Workspace ws;
    PlotConfig a;
    PlotConfig b;

    a.name = QStringLiteral("Питание");
    a.timeMode = TimeMode::Pc;
    a.wallClock = true;
    a.spanUs = 2500000;
    a.traces = {trace(QStringLiteral("1A/K_OK/STATE"), TraceStyle::State, 3),
                trace(QStringLiteral("1A/Плата/Напряжение"), TraceStyle::Analog, 7)};
    b.name = QStringLiteral("Биты");
    b.traces = {trace(QStringLiteral("2B/X/BIT"), TraceStyle::Bit, 1)};
    ws.plots = {a, b};
    ws.current = 1;
    ws.windowGeometry = QByteArray("\x01\xD9\xD0\xCB\x00\xFF\x7F", 7);
    ws.windowState = QByteArray("\x00\x00\xFF\xFE\x80", 5);

    return ws;
}

QJsonObject minimal(const QJsonValue &plots = QJsonArray())
{
    QJsonObject o;

    o.insert(QStringLiteral("format"), QStringLiteral("unimon-workspace"));
    o.insert(QStringLiteral("version"), 1);
    o.insert(QStringLiteral("plots"), plots);

    return o;
}

QJsonObject plotJson(const QJsonObject &fields, const QJsonArray &traces = QJsonArray())
{
    QJsonObject p = fields;

    p.insert(QStringLiteral("traces"), traces);

    return p;
}

QJsonObject traceJson(const QString &path, const QJsonValue &color = 0)
{
    QJsonObject t;

    t.insert(QStringLiteral("path"), path);
    t.insert(QStringLiteral("color"), color);

    return t;
}

bool writeText(const QString &path, const QByteArray &data)
{
    QFile f(path);

    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
}

} // namespace

class TestWorkspace : public QObject
{
    Q_OBJECT

private slots:
    void jsonRoundTrip()
    {
        const Workspace ws = sample();
        Workspace out;
        QString error;

        QVERIFY2(Workspace::fromJson(ws.toJson(), out, &error), qPrintable(error));
        QVERIFY(out == ws);
    }

    void groupsRoundTripAndTolerateHandEdits()
    {
        Workspace ws = sample();

        QVERIFY(!ws.plots.isEmpty() && !ws.plots[0].traces.isEmpty());
        ws.plots[0].groups = {GroupConfig{QStringLiteral("Канал К"), true}, GroupConfig{QStringLiteral("пустая"), false}};
        ws.plots[0].traces[0].group = QStringLiteral("Канал К");
        ws.plots[0].nameWidth = 345;
        ws.plots[0].rowZoom = 2.5;

        Workspace out;
        QString error;

        QVERIFY2(Workspace::fromJson(ws.toJson(), out, &error), qPrintable(error));
        QVERIFY(out == ws);

        /* Без групп ключа "groups" в файле нет, а у луча вне групп нет ключа "group". */
        const QJsonObject plain = sample().toJson().value(QStringLiteral("plots")).toArray().at(0).toObject();

        QVERIFY(!plain.contains(QStringLiteral("groups")));
        QVERIFY(!plain.value(QStringLiteral("traces")).toArray().at(0).toObject().contains(QStringLiteral("group")));

        /* Группа названа только у луча, а в списке повтор и пустое имя: файл всё равно читается. */
        QJsonObject json = ws.toJson();
        QJsonArray plots = json.value(QStringLiteral("plots")).toArray();
        QJsonObject plot = plots.at(0).toObject();
        QJsonArray traces = plot.value(QStringLiteral("traces")).toArray();
        QJsonObject trace = traces.at(0).toObject();
        QJsonArray groups = plot.value(QStringLiteral("groups")).toArray();

        trace.insert(QStringLiteral("group"), QStringLiteral("новая"));
        traces.replace(0, trace);
        groups.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("пустая")}});
        groups.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("  ")}});
        plot.insert(QStringLiteral("traces"), traces);
        plot.insert(QStringLiteral("groups"), groups);
        plots.replace(0, plot);
        json.insert(QStringLiteral("plots"), plots);

        QVERIFY2(Workspace::fromJson(json, out, &error), qPrintable(error));
        QCOMPARE(out.plots[0].groups.size(), 3);
        QCOMPARE(out.plots[0].groups[2].name, QStringLiteral("новая"));
        QCOMPARE(out.plots[0].traces[0].group, QStringLiteral("новая"));
    }

    void windowObjectOnlyWhenNotEmpty()
    {
        Workspace ws = sample();

        ws.windowGeometry.clear();
        QVERIFY(ws.toJson().contains(QStringLiteral("window")));
        ws.windowState.clear();
        QVERIFY(!ws.toJson().contains(QStringLiteral("window")));
    }

    void fileRoundTrip()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        const QString path = dir.filePath(QStringLiteral("экран.unimon"));
        const Workspace ws = sample();
        Workspace out;
        QString error;

        QVERIFY2(ws.save(path, &error), qPrintable(error));
        QVERIFY2(Workspace::load(path, out, &error), qPrintable(error));
        QVERIFY(out == ws);
    }

    void fileIsIndentedUtf8()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        const QString path = dir.filePath(QStringLiteral("a.unimon"));

        QVERIFY(sample().save(path));

        QFile f(path);

        QVERIFY(f.open(QIODevice::ReadOnly));

        const QByteArray data = f.readAll();

        QVERIFY(data.contains("\n    "));
        QVERIFY(data.contains(QStringLiteral("Питание").toUtf8()));
    }

    void saveToBadPathFails()
    {
        QTemporaryDir dir;
        QString error;

        QVERIFY(dir.isValid());
        QVERIFY(!sample().save(dir.filePath(QStringLiteral("нет/такого/a.unimon")), &error));
        QVERIFY(!error.isEmpty());
    }

    void unknownKeysAreIgnored()
    {
        QJsonObject t = traceJson(QStringLiteral("a/b/c"), 2);

        t.insert(QStringLiteral("extra"), true);

        const QJsonObject p = plotJson({{QStringLiteral("name"), QStringLiteral("P")}, {QStringLiteral("zzz"), 1}},
                                       {t});
        QJsonObject o = minimal(QJsonArray{p});
        Workspace out;

        o.insert(QStringLiteral("future"), QJsonObject());
        QVERIFY(Workspace::fromJson(o, out));
        QCOMPARE(out.plots.size(), 1);
        QCOMPARE(out.plots[0].name, QStringLiteral("P"));
        QCOMPARE(out.plots[0].traces[0].color, 2);
    }

    void missingFieldsGetDefaults()
    {
        QJsonObject o;
        Workspace out;
        const PlotConfig defaults;

        o.insert(QStringLiteral("format"), QStringLiteral("unimon-workspace"));
        QVERIFY(Workspace::fromJson(o, out));
        QVERIFY(out.plots.isEmpty());
        QCOMPARE(out.current, 0);
        QVERIFY(out.windowGeometry.isEmpty());
        QVERIFY(out.windowState.isEmpty());

        QJsonObject tr;

        tr.insert(QStringLiteral("path"), QStringLiteral("a/b/c"));
        QVERIFY(Workspace::fromJson(minimal(QJsonArray{QJsonObject{{QStringLiteral("traces"), QJsonArray{tr}}}}),
                                    out));
        QCOMPARE(out.plots.size(), 1);
        QCOMPARE(out.plots[0].name, QString());
        QVERIFY(out.plots[0].timeMode == defaults.timeMode);
        QCOMPARE(out.plots[0].spanUs, defaults.spanUs);
        QCOMPARE(out.plots[0].traces.size(), 1);
        QVERIFY(out.plots[0].traces[0].style == TraceStyle::Auto);
        QCOMPARE(out.plots[0].traces[0].color, 0);
    }

    void unknownStyleAndModeFallBack()
    {
        const QJsonObject p = plotJson({{QStringLiteral("timeMode"), QStringLiteral("lunar")}},
                                       {QJsonObject{{QStringLiteral("path"), QStringLiteral("a")},
                                                    {QStringLiteral("style"), QStringLiteral("zigzag")}}});
        Workspace out;

        QVERIFY(Workspace::fromJson(minimal(QJsonArray{p}), out));
        QVERIFY(out.plots[0].timeMode == TimeMode::Device);
        QVERIFY(out.plots[0].traces[0].style == TraceStyle::Auto);
    }

    void badSpanFallsBack()
    {
        const TimeUs def = PlotConfig().spanUs;
        const QJsonValue bad[] = {QJsonValue(QStringLiteral("10")), QJsonValue(0), QJsonValue(-5),
                                  QJsonValue(QJsonValue::Null), QJsonValue(true)};

        for (const QJsonValue &v : bad) {
            Workspace out;

            QVERIFY(Workspace::fromJson(minimal(QJsonArray{plotJson({{QStringLiteral("spanUs"), v}})}), out));
            QCOMPARE(out.plots[0].spanUs, def);
        }

        Workspace ok;

        QVERIFY(Workspace::fromJson(minimal(QJsonArray{plotJson({{QStringLiteral("spanUs"), 777}})}), ok));
        QCOMPARE(ok.plots[0].spanUs, TimeUs(777));
    }

    void negativeColorBecomesZero()
    {
        Workspace out;
        const QJsonArray traces{traceJson(QStringLiteral("a"), -4), traceJson(QStringLiteral("b"), 5)};

        QVERIFY(Workspace::fromJson(minimal(QJsonArray{plotJson({}, traces)}), out));
        QCOMPARE(out.plots[0].traces[0].color, 0);
        QCOMPARE(out.plots[0].traces[1].color, 5);
    }

    void emptyAndDuplicatePathsSkipped()
    {
        Workspace out;
        const QJsonArray traces{traceJson(QStringLiteral("a")), traceJson(QString()), traceJson(QStringLiteral("a"), 9),
                                traceJson(QStringLiteral("b"))};
        const QJsonArray second{traceJson(QStringLiteral("a"))};

        QVERIFY(Workspace::fromJson(minimal(QJsonArray{plotJson({}, traces), plotJson({}, second)}), out));
        QCOMPARE(out.plots[0].traces.size(), 2);
        QCOMPARE(out.plots[0].traces[0].path, QStringLiteral("a"));
        QCOMPARE(out.plots[0].traces[0].color, 0);
        QCOMPARE(out.plots[0].traces[1].path, QStringLiteral("b"));
        // тот же путь на другом графике - не повтор
        QCOMPARE(out.plots[1].traces.size(), 1);
    }

    void currentIsClamped()
    {
        Workspace out;
        QJsonObject o = minimal(QJsonArray{plotJson({}), plotJson({})});

        o.insert(QStringLiteral("current"), 5);
        QVERIFY(Workspace::fromJson(o, out));
        QCOMPARE(out.current, 0);

        o.insert(QStringLiteral("current"), -1);
        QVERIFY(Workspace::fromJson(o, out));
        QCOMPARE(out.current, 0);

        o.insert(QStringLiteral("current"), 1);
        QVERIFY(Workspace::fromJson(o, out));
        QCOMPARE(out.current, 1);

        o = minimal();
        o.insert(QStringLiteral("current"), 3);
        QVERIFY(Workspace::fromJson(o, out));
        QCOMPARE(out.current, 0);
    }

    void fromJsonErrors()
    {
        Workspace out = sample();
        const Workspace before = out;
        QString error;
        QJsonObject o = minimal();

        o.insert(QStringLiteral("format"), QStringLiteral("other"));
        QVERIFY(!Workspace::fromJson(o, out, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(out == before);

        error.clear();
        QVERIFY(!Workspace::fromJson(QJsonObject(), out, &error));
        QVERIFY(!error.isEmpty());

        error.clear();
        o = minimal();
        o.insert(QStringLiteral("version"), kWorkspaceVersion + 1);
        QVERIFY(!Workspace::fromJson(o, out, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(out == before);

        error.clear();
        QVERIFY(!Workspace::fromJson(minimal(QStringLiteral("x")), out, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(out == before);

        // без указателя на текст ошибки тоже работает
        QVERIFY(!Workspace::fromJson(o, out));
    }

    void loadErrors()
    {
        QTemporaryDir dir;
        Workspace out = sample();
        const Workspace before = out;
        QString error;

        QVERIFY(dir.isValid());
        QVERIFY(!Workspace::load(dir.filePath(QStringLiteral("нет.unimon")), out, &error));
        QVERIFY(!error.isEmpty());

        const QString bad = dir.filePath(QStringLiteral("bad.unimon"));

        QVERIFY(writeText(bad, "{ not json"));
        error.clear();
        QVERIFY(!Workspace::load(bad, out, &error));
        QVERIFY(!error.isEmpty());

        QVERIFY(writeText(bad, "[1, 2]"));
        error.clear();
        QVERIFY(!Workspace::load(bad, out, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(out == before);
    }

    void equalityComparesAllFields()
    {
        const Workspace base = sample();
        Workspace w = base;

        QVERIFY(w == base);
        w.current = 0;
        QVERIFY(!(w == base));

        w = base;
        w.windowGeometry.append('x');
        QVERIFY(!(w == base));

        w = base;
        w.windowState.clear();
        QVERIFY(!(w == base));

        w = base;
        w.plots[0].name = QStringLiteral("иное");
        QVERIFY(!(w == base));

        w = base;
        w.plots[0].timeMode = TimeMode::Device;
        QVERIFY(!(w == base));

        w = base;
        w.plots[0].spanUs += 1;
        QVERIFY(!(w == base));

        w = base;
        w.plots[0].traces[0].color += 1;
        QVERIFY(!(w == base));

        w = base;
        w.plots[0].traces.removeLast();
        QVERIFY(!(w == base));
    }

    void sessionRoundTrip()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        Session s;

        s.workspace = sample();
        s.workspacePath = QStringLiteral("D:/Стенд/экран.unimon");
        s.recentWorkspaces = QStringList{QStringLiteral("D:/Стенд/экран.unimon"), QStringLiteral("D:/b.unimon")};
        s.captureDir = QStringLiteral("D:/Захваты");
        s.workspaceDir = QStringLiteral("D:/Стенд");

        const QString path = dir.filePath(QStringLiteral("session.json"));
        Session out;
        QString error;

        QVERIFY2(s.save(path, &error), qPrintable(error));
        QVERIFY2(Session::load(path, out, &error), qPrintable(error));
        QVERIFY(out.workspace == s.workspace);
        QCOMPARE(out.workspacePath, s.workspacePath);
        QCOMPARE(out.recentWorkspaces, s.recentWorkspaces);
        QCOMPARE(out.captureDir, s.captureDir);
        QCOMPARE(out.workspaceDir, s.workspaceDir);
        QCOMPARE(out.signalSort, NameSort::Schema);

        /* Порядок дерева сигналов. */
        for (const NameSort sort : {NameSort::Ascending, NameSort::Descending, NameSort::Schema}) {
            s.signalSort = sort;
            QVERIFY2(s.save(path, &error), qPrintable(error));
            QVERIFY2(Session::load(path, out, &error), qPrintable(error));
            QCOMPARE(out.signalSort, sort);
        }
    }

    void sessionSaveCreatesDirectory()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        const QString path = dir.filePath(QStringLiteral("a/б/session.json"));
        QString error;

        QVERIFY2(Session().save(path, &error), qPrintable(error));
        QVERIFY(QFile::exists(path));
    }

    void sessionLoadMissingKeepsOut()
    {
        QTemporaryDir dir;
        Session out;

        QVERIFY(dir.isValid());
        out.captureDir = QStringLiteral("keep");

        QString error;

        QVERIFY(!Session::load(dir.filePath(QStringLiteral("none.json")), out, &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(out.captureDir, QStringLiteral("keep"));
    }

    void sessionLoadRejectsGarbage()
    {
        QTemporaryDir dir;
        Session out;
        const QString path = dir.filePath(QStringLiteral("s.json"));

        QVERIFY(dir.isValid());
        out.captureDir = QStringLiteral("keep");

        QVERIFY(writeText(path, "{ broken"));
        QVERIFY(!Session::load(path, out));

        QVERIFY(writeText(path, "[]"));
        QVERIFY(!Session::load(path, out));

        QVERIFY(writeText(path, "{\"format\":\"unimon-workspace\",\"captureDir\":\"x\"}"));
        QVERIFY(!Session::load(path, out));
        QCOMPARE(out.captureDir, QStringLiteral("keep"));
    }

    void sessionBrokenWorkspaceDoesNotBlockRest()
    {
        QTemporaryDir dir;
        Session out;
        const QString path = dir.filePath(QStringLiteral("s.json"));

        QVERIFY(dir.isValid());
        out.workspace = sample();

        QVERIFY(writeText(path,
                          "{\"format\":\"unimon-session\",\"version\":1,"
                          "\"workspace\":{\"format\":\"unimon-workspace\",\"version\":99},"
                          "\"workspacePath\":\"p.unimon\",\"recent\":[\"p.unimon\"],\"captureDir\":\"cap\"}"));
        QVERIFY(Session::load(path, out));
        QVERIFY(out.workspace == Workspace());
        QCOMPARE(out.workspacePath, QStringLiteral("p.unimon"));
        QCOMPARE(out.recentWorkspaces, QStringList{QStringLiteral("p.unimon")});
        QCOMPARE(out.captureDir, QStringLiteral("cap"));
        QCOMPARE(out.workspaceDir, QString());
    }

    void touchRecentOrderAndDuplicates()
    {
        Session s;

        s.touchRecent(QStringLiteral("a"));
        s.touchRecent(QStringLiteral("b"));
        s.touchRecent(QStringLiteral("c"));
        s.touchRecent(QStringLiteral("a"));
        QCOMPARE(s.recentWorkspaces, (QStringList{QStringLiteral("a"), QStringLiteral("c"), QStringLiteral("b")}));

        s.touchRecent(QString());
        QCOMPARE(s.recentWorkspaces.size(), 3);

#ifdef Q_OS_WIN
        s.touchRecent(QStringLiteral("B"));
        QCOMPARE(s.recentWorkspaces, (QStringList{QStringLiteral("B"), QStringLiteral("a"), QStringLiteral("c")}));
#else
        s.touchRecent(QStringLiteral("B"));
        QCOMPARE(s.recentWorkspaces.size(), 4);
#endif
    }

    void touchRecentTruncates()
    {
        Session s;

        for (int i = 0; i < Session::kMaxRecent + 5; ++i) {
            s.touchRecent(QStringLiteral("f%1").arg(i));
        }

        QCOMPARE(s.recentWorkspaces.size(), Session::kMaxRecent);
        QCOMPARE(s.recentWorkspaces.first(), QStringLiteral("f%1").arg(Session::kMaxRecent + 4));
        QCOMPARE(s.recentWorkspaces.last(), QStringLiteral("f5"));
    }

    /* Тема и выбор источников переживают сохранение; в старом файле их нет и остаются умолчания. */
    void sessionThemeAndSources()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        Session s;
        Session out;
        const QString path = dir.filePath(QStringLiteral("s.json"));

        QVERIFY(s.darkTheme);
        QVERIFY(s.sources.udp);
        QCOMPARE(s.sources.port, 12345);

        s.darkTheme = false;
        s.sources.udp = false;
        s.sources.port = 4242;
        s.sources.adapters = QStringList{QStringLiteral("\\Device\\NPF_{A}"), QStringLiteral("eth1")};
        s.sources.serial = {SerialChoice{QStringLiteral("COM3"), 921600, true},
                            SerialChoice{QStringLiteral("COM7"), 9600, false}};
        s.sources.reconnect = true;

        QVERIFY(s.save(path));
        QVERIFY(Session::load(path, out));
        QVERIFY(!out.darkTheme);
        QVERIFY(out.sources == s.sources);
        QVERIFY(out.sources.reconnect);

        QVERIFY(writeText(path, "{\"format\":\"unimon-session\",\"version\":1,\"captureDir\":\"cap\"}"));
        out = Session();
        QVERIFY(Session::load(path, out));
        QVERIFY(out.darkTheme);
        QVERIFY(out.sources == SourceChoice());

        /* Испорченный порт заменяется умолчанием, остальное читается. */
        QVERIFY(writeText(path,
                          "{\"format\":\"unimon-session\",\"version\":1,\"theme\":\"light\","
                          "\"sources\":{\"udp\":false,\"port\":70000,\"adapters\":[\"x\",\"x\",\"\"]}}"));
        QVERIFY(Session::load(path, out));
        QVERIFY(!out.darkTheme);
        QVERIFY(!out.sources.udp);
        QCOMPARE(out.sources.port, 12345);
        QCOMPARE(out.sources.adapters, QStringList{QStringLiteral("x")});

        /* Порты: повтор и пустое имя отбрасываются, скорость вне разумного заменяется обычной. */
        QVERIFY(writeText(path,
                          "{\"format\":\"unimon-session\",\"version\":1,"
                          "\"sources\":{\"serial\":[{\"port\":\"COM3\",\"baud\":5,\"on\":true},"
                          "{\"port\":\"COM3\",\"baud\":9600},{\"port\":\"\",\"baud\":9600},"
                          "{\"port\":\"COM9\",\"baud\":460800}]}}"));
        QVERIFY(Session::load(path, out));
        QCOMPARE(out.sources.serial, QVector<SerialChoice>({SerialChoice{QStringLiteral("COM3"), 115200, true},
                                                            SerialChoice{QStringLiteral("COM9"), 460800, false}}));
    }

    /* Выбор экспорта в CSV запоминается; без ключа и с испорченными значениями - умолчания. */
    void sessionExportChoice()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        Session s;
        Session out;
        const QString path = dir.filePath(QStringLiteral("s.json"));

        QVERIFY(s.exportChoice == ExportChoice());
        QVERIFY(s.exportChoice.form == CsvForm::Wide);
        QCOMPARE(s.exportChoice.separator, QChar(QLatin1Char(';')));
        QCOMPARE(s.exportChoice.decimal, QChar(QLatin1Char(',')));
        QVERIFY(s.exportChoice.bom);

        s.exportChoice.form = CsvForm::Long;
        s.exportChoice.time = CsvTime::Both;
        s.exportChoice.raw = true;
        s.exportChoice.separator = QLatin1Char('\t');
        s.exportChoice.decimal = QLatin1Char('.');
        s.exportChoice.bom = false;
        s.exportChoice.dir = QStringLiteral("D:/выгрузка");

        QVERIFY(s.save(path));
        QVERIFY(Session::load(path, out));
        QVERIFY(out.exportChoice == s.exportChoice);

        QVERIFY(writeText(path, "{\"format\":\"unimon-session\",\"version\":1}"));
        QVERIFY(Session::load(path, out));
        QVERIFY(out.exportChoice == ExportChoice());

        /* Разделитель, совпадающий с десятичным знаком, - испорченный файл: оба по умолчанию. */
        QVERIFY(writeText(path, "{\"format\":\"unimon-session\",\"version\":1,"
                                "\"export\":{\"form\":\"tall\",\"time\":\"wall\",\"separator\":\",\",\"decimal\":\",\"}}"));
        QVERIFY(Session::load(path, out));
        QVERIFY(out.exportChoice.form == CsvForm::Wide);
        QVERIFY(out.exportChoice.time == CsvTime::Wall);
        QCOMPARE(out.exportChoice.separator, QChar(QLatin1Char(';')));
        QCOMPARE(out.exportChoice.decimal, QChar(QLatin1Char(',')));
    }

    /* Куда писать захват запоминается; без ключа и с испорченными значениями - умолчания (временный файл). */
    void sessionRecordingChoice()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        Session s;
        Session out;
        const QString path = dir.filePath(QStringLiteral("s.json"));

        QVERIFY(s.recording == RecordingChoice());
        QVERIFY(!s.recording.folder);
        QCOMPARE(s.recording.periodMinutes, 60);
        QCOMPARE(s.recording.partMb, 1024);
        QVERIFY(!s.recording.ring);
        QCOMPARE(s.recording.ringGb, 100);
        QCOMPARE(s.recording.ringDays, 0);
        QCOMPARE(s.recording.minFreeGb, 2);

        s.recording.folder = true;
        s.recording.path = QStringLiteral("D:/архив");
        s.recording.periodMinutes = 15;
        s.recording.partMb = 512;
        s.recording.ring = true;
        s.recording.ringGb = 300;
        s.recording.ringDays = 90;
        s.recording.minFreeGb = 10;

        QVERIFY(s.save(path));
        QVERIFY(Session::load(path, out));
        QVERIFY(out.recording == s.recording);

        /* Старый файл без ключа. */
        QVERIFY(writeText(path, "{\"format\":\"unimon-session\",\"version\":1}"));
        QVERIFY(Session::load(path, out));
        QVERIFY(out.recording == RecordingChoice());

        /* Числа вне разумного - по умолчанию; папка без пути - временный файл. */
        QVERIFY(writeText(path, "{\"format\":\"unimon-session\",\"version\":1,"
                                "\"recording\":{\"mode\":\"folder\",\"folder\":\"\",\"periodMin\":0,\"partMb\":-5,"
                                "\"limit\":\"ring\",\"ringGb\":-1,\"ringDays\":99999999,\"minFreeGb\":0}}"));
        QVERIFY(Session::load(path, out));
        QVERIFY(!out.recording.folder);
        QVERIFY(out.recording.ring);
        QCOMPARE(out.recording.periodMinutes, 60);
        QCOMPARE(out.recording.partMb, 1024);
        QCOMPARE(out.recording.ringGb, 100);
        QCOMPARE(out.recording.ringDays, 0);
        QCOMPARE(out.recording.minFreeGb, 2);
    }

    void defaultPathEndsWithSessionJson()
    {
        QStandardPaths::setTestModeEnabled(true);
        QVERIFY(Session::defaultPath().endsWith(QStringLiteral("/session.json")));
        QStandardPaths::setTestModeEnabled(false);
    }
};

QTEST_GUILESS_MAIN(TestWorkspace)
#include "tst_workspace.moc"
