#include "unimon/agent/query.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

using namespace um;

namespace {

constexpr TimeUs kSec = 1000000;

TimeUs us(const double sec)
{
    return static_cast<TimeUs>(std::llround(sec * 1e6));
}

qint64 num(const QJsonValue &v)
{
    return v.toVariant().toLongLong();
}

/*
 * Захват из одного устройства T/G.
 *   Эпоха 0: пакеты на 1..9 с, приём [1 с, 9 с].
 *   Перезапуск: время устройства ушло назад. Эпоха 1: пакеты на 10..13 с, приём [10 с, 13 с].
 *   Захват остановлен на 20 с: "живого" продления интервала нет.
 * Время устройства совпадает с общей осью (в эпохе 1 сдвиг 9,5 с), поэтому моменты ниже - в секундах оси.
 *
 *   MODE (enum IDLE/RUN/ERR): 2 с IDLE, 4 с RUN, 6 с ERR, 8 с RUN | 11 с RUN, 12 с IDLE
 *   TEMP (unsigned, 0,1 C на код):   2 с 100, 4 с 200, 6 с 150, 8 с 300 | 11 с 50
 *   FLAG (bool):                     2 с 0, 3 с 1, 5 с 0, 7 с 1
 *   MSG (текст):                     2 с "boot ok", 5 с "error E42", 8 с "idle"
 */
struct Fixture {
    Registry registry;
    MarkStore marks;
    CaptureQuery query{&registry, &marks};
    int group = 0;
    quint32 gen0 = 0;
    quint32 gen1 = 0;
    int mode = 0;
    int temp = 0;
    int flag = 0;
    int msg = 0;

    Fixture()
    {
        registry.startClock(0);
        registry.stopClock(20 * kSec);

        const int device = registry.ensureDevice(QStringLiteral("T"), QStringLiteral("test"));
        DeviceClock &clock = registry.device(device).clock;

        group = registry.ensureGroup(device, QStringLiteral("G"));

        for (int k = 1; k <= 9; k++) {
            gen0 = clock.feed(k * kSec, k * kSec).generation;
        }

        for (int k = 10; k <= 13; k++) {
            gen1 = clock.feed(k * kSec, k * kSec - 9500000).generation;
        }

        auto dict = std::make_shared<EnumDict>();

        dict->names = {{0, QStringLiteral("IDLE")}, {1, QStringLiteral("RUN")}, {2, QStringLiteral("ERR")}};

        mode = registry.defineSignal(group, QStringLiteral("MODE"), ValueKind::Enum, 8, dict);

        SignalDesc tempDesc;

        tempDesc.kind = ValueKind::Unsigned;
        tempDesc.bitWidth = 16;
        tempDesc.unit = QStringLiteral("C");
        tempDesc.scale = 0.1;
        temp = registry.defineSignal(group, QStringLiteral("TEMP"), tempDesc);
        flag = registry.defineSignal(group, QStringLiteral("FLAG"), ValueKind::Bool, 1, nullptr);
        msg = registry.defineSignal(group, QStringLiteral("MSG"), ValueKind::Text, 0, nullptr);

        sample(mode, 2, 0);
        sample(mode, 4, 1);
        sample(mode, 6, 2);
        sample(mode, 8, 1);
        sample(mode, 11, 1);
        sample(mode, 12, 0);

        sample(temp, 2, 100);
        sample(temp, 4, 200);
        sample(temp, 6, 150);
        sample(temp, 8, 300);
        sample(temp, 11, 50);

        sample(flag, 2, 0);
        sample(flag, 3, 1);
        sample(flag, 5, 0);
        sample(flag, 7, 1);

        text(2, QStringLiteral("boot ok"));
        text(5, QStringLiteral("error E42"));
        text(8, QStringLiteral("idle"));
    }

    void sample(const int id, const double sec, const qint64 value)
    {
        const TimeUs t = us(sec);
        const bool second = t >= 10 * kSec;

        registry.signal(id).series.append(t, second ? t - 9500000 : t, value, second ? gen1 : gen0);
    }

    void text(const double sec, const QString &s)
    {
        sample(msg, sec, registry.signal(msg).texts->intern(s));
    }

    /* Сигнал с n отсчётами на 2 мс друг от друга от 1 с (в эпохе 0), значения 0..n-1; n не больше 3999. */
    int addCounter(const int n)
    {
        const int id = registry.defineSignal(group, QStringLiteral("CNT"), ValueKind::Unsigned, 16, nullptr);

        for (int i = 0; i < n; i++) {
            registry.signal(id).series.append(kSec + i * 2000, kSec + i * 2000, i, gen0);
        }

        return id;
    }

    /* Успешный вызов: ошибка считается провалом теста. */
    QJsonObject ok(const QString &tool, const QJsonObject &args = QJsonObject())
    {
        QString error;
        const QJsonObject result = query.call(tool, args, &error);

        if (!error.isEmpty()) {
            QTest::qFail(qPrintable(QStringLiteral("%1 failed: %2").arg(tool, error)), __FILE__, __LINE__);
        }

        return result;
    }

    /* Вызов, который должен закончиться ошибкой; возвращает её текст. */
    QString fail(const QString &tool, const QJsonObject &args = QJsonObject())
    {
        QString error;

        query.call(tool, args, &error);

        if (error.isEmpty()) {
            QTest::qFail(qPrintable(QStringLiteral("%1: error expected").arg(tool)), __FILE__, __LINE__);
        }

        return error;
    }
};

QJsonObject obj(std::initializer_list<QPair<QString, QJsonValue>> list)
{
    return QJsonObject(list);
}

QJsonArray paths(const QStringList &list)
{
    return QJsonArray::fromStringList(list);
}

const QString kMode = QStringLiteral("T/G/MODE");
const QString kTemp = QStringLiteral("T/G/TEMP");
const QString kFlag = QStringLiteral("T/G/FLAG");
const QString kMsg = QStringLiteral("T/G/MSG");

} // namespace

class TestQuery : public QObject
{
    Q_OBJECT

private slots:
    void fixtureShape()
    {
        Fixture f;
        const DeviceClock &clock = f.registry.device(0).clock;

        QCOMPARE(clock.restarts(), quint32(1));
        QCOMPARE(clock.segments().size(), 2);
        QCOMPARE(clock.segments()[1].startDev + clock.segments()[1].offset, TimeUs(10 * kSec));
    }

    void toolsAreDescribed()
    {
        const QJsonArray tools = CaptureQuery::tools();
        QStringList names;

        for (const QJsonValue t : tools) {
            const QJsonObject o = t.toObject();

            names.append(o.value(QStringLiteral("name")).toString());
            QVERIFY(!o.value(QStringLiteral("description")).toString().isEmpty());
            QCOMPARE(o.value(QStringLiteral("inputSchema")).toObject().value(QStringLiteral("type")).toString(), QStringLiteral("object"));
            QVERIFY(o.value(QStringLiteral("inputSchema")).toObject().contains(QStringLiteral("properties")));
        }

        const QStringList expected = {QStringLiteral("capture_info"), QStringLiteral("list_signals"), QStringLiteral("value_at"),
                                      QStringLiteral("changes"),      QStringLiteral("timeline"),     QStringLiteral("find"),
                                      QStringLiteral("durations"),    QStringLiteral("stats"),        QStringLiteral("list_marks"),
                                      QStringLiteral("add_mark"),     QStringLiteral("update_mark"),  QStringLiteral("remove_mark"),
                                      QStringLiteral("show"),         QStringLiteral("export_csv"),
                                      QStringLiteral("archive_overview"), QStringLiteral("archive_summary"),
                                      QStringLiteral("load_window")};

        QCOMPARE(names, expected);
    }

    void unknownToolAndBadArguments()
    {
        Fixture f;

        QVERIFY(f.fail(QStringLiteral("nope")).contains(QStringLiteral("Unknown tool")));
        QVERIFY(f.fail(QStringLiteral("changes"), obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("limt"), 5}}))
                    .contains(QStringLiteral("Unknown argument 'limt'")));
        QVERIFY(f.fail(QStringLiteral("changes")).contains(QStringLiteral("'signal'")));
        QVERIFY(f.fail(QStringLiteral("changes"), obj({{QStringLiteral("signal"), 5}})).contains(QStringLiteral("'signal'")));
        QVERIFY(f.fail(QStringLiteral("changes"), obj({{QStringLiteral("signal"), QStringLiteral("T/G/NOPE")}}))
                    .contains(QStringLiteral("Unknown signal 'T/G/NOPE'")));
        QVERIFY(f.fail(QStringLiteral("changes"), obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("limit"), 0}}))
                    .contains(QStringLiteral("'limit'")));
        QVERIFY(f.fail(QStringLiteral("changes"), obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("offset"), -1}}))
                    .contains(QStringLiteral("'offset'")));
        QVERIFY(f.fail(QStringLiteral("changes"), obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("from_us"), 1.5}}))
                    .contains(QStringLiteral("'from_us'")));
        QVERIFY(f.fail(QStringLiteral("changes"), obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("from_us"), QStringLiteral("1")}}))
                    .contains(QStringLiteral("'from_us'")));
        QVERIFY(f.fail(QStringLiteral("changes"),
                       obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("from_us"), 5}, {QStringLiteral("to_us"), 4}}))
                    .contains(QStringLiteral("from_us")));
        QVERIFY(f.fail(QStringLiteral("value_at"), obj({{QStringLiteral("signals"), QJsonArray()}, {QStringLiteral("time_us"), 1}}))
                    .contains(QStringLiteral("'signals'")));
        QVERIFY(f.fail(QStringLiteral("value_at"), obj({{QStringLiteral("signals"), paths({kMode})}})).contains(QStringLiteral("'time_us'")));

        /* Без указателя на ошибку вызов тоже работает. */
        QVERIFY(f.query.call(QStringLiteral("nope"), QJsonObject(), nullptr).isEmpty());
    }

    void blockedAnswersEveryTool()
    {
        Fixture f;
        int shown = 0;

        connect(&f.query, &CaptureQuery::showRequested, this, [&shown]() { shown++; });

        f.query.setBlocked(QStringLiteral("Capture is running"));

        for (const QJsonValue t : CaptureQuery::tools()) {
            const QString name = t.toObject().value(QStringLiteral("name")).toString();

            QCOMPARE(f.fail(name), QStringLiteral("Capture is running"));
        }

        QCOMPARE(f.fail(QStringLiteral("show"), obj({{QStringLiteral("time_us"), 5}})), QStringLiteral("Capture is running"));
        QCOMPARE(f.fail(QStringLiteral("nope")), QStringLiteral("Capture is running"));
        QCOMPARE(shown, 0);

        f.query.setBlocked(QString());
        QVERIFY(!f.ok(QStringLiteral("capture_info")).isEmpty());
    }

    void captureInfo()
    {
        Fixture f;

        f.marks.setNote(QStringLiteral("стенд 2"));
        f.marks.add(Mark());

        const QJsonObject r = f.ok(QStringLiteral("capture_info"));
        const QJsonArray devices = r.value(QStringLiteral("devices")).toArray();

        QCOMPARE(num(r.value(QStringLiteral("duration_us"))), qint64(20 * kSec));
        QCOMPARE(r.value(QStringLiteral("note")).toString(), QStringLiteral("стенд 2"));
        QCOMPARE(num(r.value(QStringLiteral("marks"))), qint64(1));
        QCOMPARE(num(r.value(QStringLiteral("history_samples"))), qint64(18));
        QCOMPARE(num(r.value(QStringLiteral("history_trimmed"))), qint64(0));
        QVERIFY(r.value(QStringLiteral("files")).toArray().isEmpty());
        QCOMPARE(devices.size(), 1);

        const QJsonObject d = devices[0].toObject();
        const QJsonArray spans = d.value(QStringLiteral("receive_spans")).toArray();

        QCOMPARE(d.value(QStringLiteral("name")).toString(), QStringLiteral("T"));
        QCOMPARE(d.value(QStringLiteral("origin")).toString(), QStringLiteral("test"));
        QCOMPARE(num(d.value(QStringLiteral("groups"))), qint64(1));
        QCOMPARE(num(d.value(QStringLiteral("signals"))), qint64(4));
        QCOMPARE(num(d.value(QStringLiteral("restarts"))), qint64(1));
        QCOMPARE(num(d.value(QStringLiteral("packets"))), qint64(0));
        QCOMPARE(spans.size(), 2);
        QCOMPARE(num(spans[0].toObject().value(QStringLiteral("start_us"))), qint64(1 * kSec));
        QCOMPARE(num(spans[0].toObject().value(QStringLiteral("end_us"))), qint64(9 * kSec));
        QCOMPARE(num(spans[1].toObject().value(QStringLiteral("start_us"))), qint64(10 * kSec));
        QCOMPARE(num(spans[1].toObject().value(QStringLiteral("end_us"))), qint64(13 * kSec));
        QCOMPARE(num(spans[1].toObject().value(QStringLiteral("epoch"))), qint64(1));
        QVERIFY(!d.value(QStringLiteral("receive_spans_truncated")).toBool());
    }

    void captureInfoLimitsSpans()
    {
        Fixture f;
        DeviceClock &clock = f.registry.device(0).clock;

        /* Молчание дольше порога начинает новый сегмент в той же эпохе: набираем много интервалов приёма. */
        TimeUs pc = 100 * kSec;

        for (int i = 0; i < 80; i++) {
            clock.feed(pc, pc - 9500000);
            pc += 10 * kSec;
        }

        const QJsonObject d = f.ok(QStringLiteral("capture_info")).value(QStringLiteral("devices")).toArray()[0].toObject();

        QVERIFY(num(d.value(QStringLiteral("receive_spans_total"))) > 50);
        QCOMPARE(d.value(QStringLiteral("receive_spans")).toArray().size(), 50);
        QVERIFY(d.value(QStringLiteral("receive_spans_truncated")).toBool());
    }

    void captureInfoListsFiles()
    {
        Fixture f;

        /* Захват из двух файлов архива: между ними 5 с без записи, второй оборван. */
        f.query.setFiles({{QStringLiteral("D:/arch/run_14.umrec"), 0, 8 * kSec, false},
                          {QStringLiteral("D:/arch/run_15.umrec"), 13 * kSec, 20 * kSec, true}});

        const QJsonArray files = f.ok(QStringLiteral("capture_info")).value(QStringLiteral("files")).toArray();

        QCOMPARE(files.size(), 2);
        QCOMPARE(files[0].toObject().value(QStringLiteral("path")).toString(), QStringLiteral("D:/arch/run_14.umrec"));
        QCOMPARE(num(files[0].toObject().value(QStringLiteral("start_us"))), qint64(0));
        QCOMPARE(num(files[0].toObject().value(QStringLiteral("end_us"))), qint64(8 * kSec));
        QVERIFY(!files[0].toObject().value(QStringLiteral("damaged")).toBool());
        QCOMPARE(files[1].toObject().value(QStringLiteral("path")).toString(), QStringLiteral("D:/arch/run_15.umrec"));
        QCOMPARE(num(files[1].toObject().value(QStringLiteral("start_us"))), qint64(13 * kSec));
        QVERIFY(files[1].toObject().value(QStringLiteral("damaged")).toBool());
    }

    void listSignals()
    {
        Fixture f;
        const QJsonObject all = f.ok(QStringLiteral("list_signals"));
        const QJsonArray items = all.value(QStringLiteral("signals")).toArray();

        QCOMPARE(num(all.value(QStringLiteral("total"))), qint64(4));
        QVERIFY(!all.value(QStringLiteral("truncated")).toBool());
        QCOMPARE(items.size(), 4);
        QCOMPARE(items[0].toObject().value(QStringLiteral("path")).toString(), kMode);

        const QJsonObject mode = items[0].toObject();
        const QJsonObject values = mode.value(QStringLiteral("values")).toObject();

        QCOMPARE(mode.value(QStringLiteral("kind")).toString(), QStringLiteral("enum"));
        QCOMPARE(num(mode.value(QStringLiteral("bits"))), qint64(8));
        QCOMPARE(values.value(QStringLiteral("1")).toString(), QStringLiteral("RUN"));
        QCOMPARE(values.size(), 3);
        QCOMPARE(num(mode.value(QStringLiteral("samples"))), qint64(6));
        QCOMPARE(num(mode.value(QStringLiteral("first_sample_us"))), qint64(2 * kSec));
        QCOMPARE(num(mode.value(QStringLiteral("last_sample_us"))), qint64(12 * kSec));

        const QJsonObject temp = items[1].toObject();

        QCOMPARE(temp.value(QStringLiteral("kind")).toString(), QStringLiteral("unsigned"));
        QCOMPARE(temp.value(QStringLiteral("unit")).toString(), QStringLiteral("C"));
        QCOMPARE(temp.value(QStringLiteral("scale")).toDouble(), 0.1);
        QVERIFY(!temp.contains(QStringLiteral("values")));
        QCOMPARE(items[2].toObject().value(QStringLiteral("kind")).toString(), QStringLiteral("bool"));
        QCOMPARE(items[3].toObject().value(QStringLiteral("kind")).toString(), QStringLiteral("text"));

        /* Подстрока без учёта регистра. */
        const QJsonObject filtered = f.ok(QStringLiteral("list_signals"), obj({{QStringLiteral("filter"), QStringLiteral("g/te")}}));

        QCOMPARE(num(filtered.value(QStringLiteral("total"))), qint64(1));
        QCOMPARE(filtered.value(QStringLiteral("signals")).toArray()[0].toObject().value(QStringLiteral("path")).toString(), kTemp);
        QCOMPARE(num(f.ok(QStringLiteral("list_signals"), obj({{QStringLiteral("filter"), QStringLiteral("zzz")}})).value(QStringLiteral("total"))),
                 qint64(0));

        /* Страницы. */
        const QJsonObject page = f.ok(QStringLiteral("list_signals"), obj({{QStringLiteral("limit"), 2}, {QStringLiteral("offset"), 1}}));

        QCOMPARE(page.value(QStringLiteral("signals")).toArray().size(), 2);
        QCOMPARE(page.value(QStringLiteral("signals")).toArray()[0].toObject().value(QStringLiteral("path")).toString(), kTemp);
        QVERIFY(page.value(QStringLiteral("truncated")).toBool());
        QCOMPARE(num(page.value(QStringLiteral("next_offset"))), qint64(3));
        QCOMPARE(num(page.value(QStringLiteral("total"))), qint64(4));

        const QJsonObject last = f.ok(QStringLiteral("list_signals"), obj({{QStringLiteral("limit"), 2}, {QStringLiteral("offset"), 3}}));

        QCOMPARE(last.value(QStringLiteral("signals")).toArray().size(), 1);
        QVERIFY(!last.value(QStringLiteral("truncated")).toBool());
    }

    void listSignalsEmptySeries()
    {
        Fixture f;

        f.registry.defineSignal(f.group, QStringLiteral("EMPTY"), ValueKind::Signed, 8, nullptr);

        const QJsonObject r = f.ok(QStringLiteral("list_signals"), obj({{QStringLiteral("filter"), QStringLiteral("empty")}}));
        const QJsonObject s = r.value(QStringLiteral("signals")).toArray()[0].toObject();

        QCOMPARE(num(s.value(QStringLiteral("samples"))), qint64(0));
        QVERIFY(!s.contains(QStringLiteral("first_sample_us")));
    }

    void valueAtKnownAndUnknown()
    {
        Fixture f;
        const QJsonArray all = paths({kMode, kTemp, kFlag, kMsg});
        QJsonObject r = f.ok(QStringLiteral("value_at"), obj({{QStringLiteral("signals"), all}, {QStringLiteral("time_us"), us(3)}}));
        QJsonArray v = r.value(QStringLiteral("values")).toArray();

        QCOMPARE(num(r.value(QStringLiteral("time_us"))), qint64(3 * kSec));
        QCOMPARE(v.size(), 4);
        QVERIFY(v[0].toObject().value(QStringLiteral("known")).toBool());
        QCOMPARE(v[0].toObject().value(QStringLiteral("signal")).toString(), kMode);
        QCOMPARE(num(v[0].toObject().value(QStringLiteral("value"))), qint64(0));
        QCOMPARE(v[0].toObject().value(QStringLiteral("text")).toString(), QStringLiteral("IDLE (0)"));
        QCOMPARE(num(v[0].toObject().value(QStringLiteral("since_us"))), qint64(2 * kSec));

        /* Масштаб: value - сырой код, number - физическая величина. */
        QCOMPARE(num(v[1].toObject().value(QStringLiteral("value"))), qint64(100));
        QCOMPARE(v[1].toObject().value(QStringLiteral("number")).toDouble(), 10.0);
        QCOMPARE(v[1].toObject().value(QStringLiteral("text")).toString(), QStringLiteral("10 C"));
        QCOMPARE(num(v[2].toObject().value(QStringLiteral("value"))), qint64(1));
        QVERIFY(!v[2].toObject().contains(QStringLiteral("number")));

        /* Строка: только text. */
        QVERIFY(!v[3].toObject().contains(QStringLiteral("value")));
        QCOMPARE(v[3].toObject().value(QStringLiteral("text")).toString(), QStringLiteral("boot ok"));

        /* До первого отсчёта значения нет. */
        r = f.ok(QStringLiteral("value_at"), obj({{QStringLiteral("signals"), all}, {QStringLiteral("time_us"), us(1.5)}}));
        v = r.value(QStringLiteral("values")).toArray();

        for (const QJsonValue item : v) {
            QVERIFY(!item.toObject().value(QStringLiteral("known")).toBool());
            QVERIFY(!item.toObject().contains(QStringLiteral("text")));
        }
    }

    void valueAtEpochBoundaries()
    {
        Fixture f;
        const auto at = [&f](const TimeUs t) {
            const QJsonObject r = f.ok(QStringLiteral("value_at"), obj({{QStringLiteral("signals"), paths({kMode})}, {QStringLiteral("time_us"), t}}));

            return r.value(QStringLiteral("values")).toArray()[0].toObject();
        };

        /* Конец приёма эпохи включён, сразу после него значение неизвестно. */
        QVERIFY(at(9 * kSec).value(QStringLiteral("known")).toBool());
        QCOMPARE(num(at(9 * kSec).value(QStringLiteral("value"))), qint64(1));
        QVERIFY(!at(9 * kSec + 1).value(QStringLiteral("known")).toBool());

        /* Между эпохами значение неизвестно, хотя до перезапуска оно было RUN, а после станет RUN снова. */
        QVERIFY(!at(10500000).value(QStringLiteral("known")).toBool());
        QVERIFY(!at(10999999).value(QStringLiteral("known")).toBool());

        const QJsonObject first = at(11 * kSec);

        QVERIFY(first.value(QStringLiteral("known")).toBool());
        QCOMPARE(num(first.value(QStringLiteral("since_us"))), qint64(11 * kSec));
        QCOMPARE(num(at(12500000).value(QStringLiteral("value"))), qint64(0));
        QVERIFY(at(13 * kSec).value(QStringLiteral("known")).toBool());
        QVERIFY(!at(13 * kSec + 1).value(QStringLiteral("known")).toBool());
        QVERIFY(!at(15 * kSec).value(QStringLiteral("known")).toBool());
    }

    void valueAtBadSignal()
    {
        Fixture f;

        QVERIFY(f.fail(QStringLiteral("value_at"), obj({{QStringLiteral("signals"), paths({kMode, QStringLiteral("X")})}, {QStringLiteral("time_us"), 5}}))
                    .contains(QStringLiteral("Unknown signal 'X'")));
    }

    void changesWindowAndPaging()
    {
        Fixture f;
        QJsonObject r = f.ok(QStringLiteral("changes"), obj({{QStringLiteral("signal"), kMode}}));
        QJsonArray items = r.value(QStringLiteral("changes")).toArray();

        QCOMPARE(num(r.value(QStringLiteral("total"))), qint64(6));
        QVERIFY(!r.value(QStringLiteral("truncated")).toBool());
        QCOMPARE(items.size(), 6);
        QCOMPARE(num(items[0].toObject().value(QStringLiteral("t_us"))), qint64(2 * kSec));
        QCOMPARE(items[1].toObject().value(QStringLiteral("text")).toString(), QStringLiteral("RUN (1)"));
        QVERIFY(!items[3].toObject().contains(QStringLiteral("restart")));

        /* Первый отсчёт после перезапуска помечен. */
        QCOMPARE(num(items[4].toObject().value(QStringLiteral("t_us"))), qint64(11 * kSec));
        QVERIFY(items[4].toObject().value(QStringLiteral("restart")).toBool());
        QVERIFY(!items[5].toObject().contains(QStringLiteral("restart")));

        /* Границы интервала включены с обеих сторон. */
        r = f.ok(QStringLiteral("changes"), obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("from_us"), us(4)}, {QStringLiteral("to_us"), us(6)}}));
        items = r.value(QStringLiteral("changes")).toArray();
        QCOMPARE(items.size(), 2);
        QCOMPARE(num(items[0].toObject().value(QStringLiteral("t_us"))), qint64(4 * kSec));
        QCOMPARE(num(items[1].toObject().value(QStringLiteral("t_us"))), qint64(6 * kSec));
        QCOMPARE(num(r.value(QStringLiteral("total"))), qint64(2));

        /* Чуть уже - без краёв. */
        r = f.ok(QStringLiteral("changes"),
                 obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("from_us"), us(4) + 1}, {QStringLiteral("to_us"), us(6) - 1}}));
        QCOMPARE(num(r.value(QStringLiteral("total"))), qint64(0));
        QCOMPARE(r.value(QStringLiteral("changes")).toArray().size(), 0);

        /* Только нижняя или только верхняя граница. */
        QCOMPARE(num(f.ok(QStringLiteral("changes"), obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("from_us"), us(8)}}))
                         .value(QStringLiteral("total"))),
                 qint64(3));
        QCOMPARE(num(f.ok(QStringLiteral("changes"), obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("to_us"), us(4)}}))
                         .value(QStringLiteral("total"))),
                 qint64(2));

        /* Страницы. */
        r = f.ok(QStringLiteral("changes"), obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("limit"), 2}, {QStringLiteral("offset"), 1}}));
        items = r.value(QStringLiteral("changes")).toArray();
        QCOMPARE(items.size(), 2);
        QCOMPARE(num(items[0].toObject().value(QStringLiteral("t_us"))), qint64(4 * kSec));
        QVERIFY(r.value(QStringLiteral("truncated")).toBool());
        QCOMPARE(num(r.value(QStringLiteral("next_offset"))), qint64(3));
        QCOMPARE(num(r.value(QStringLiteral("total"))), qint64(6));

        r = f.ok(QStringLiteral("changes"), obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("limit"), 2}, {QStringLiteral("offset"), 5}}));
        QCOMPARE(r.value(QStringLiteral("changes")).toArray().size(), 1);
        QVERIFY(!r.value(QStringLiteral("truncated")).toBool());

        r = f.ok(QStringLiteral("changes"), obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("offset"), 50}}));
        QCOMPARE(r.value(QStringLiteral("changes")).toArray().size(), 0);
    }

    void changesCapsLimit()
    {
        Fixture f;
        const QString cnt = QStringLiteral("T/G/CNT");

        f.addCounter(3000);

        QJsonObject r = f.ok(QStringLiteral("changes"), obj({{QStringLiteral("signal"), cnt}, {QStringLiteral("limit"), 100000}}));

        /* Потолок 2000, даже если просят больше. */
        QCOMPARE(r.value(QStringLiteral("changes")).toArray().size(), 2000);
        QCOMPARE(num(r.value(QStringLiteral("total"))), qint64(3000));
        QVERIFY(r.value(QStringLiteral("truncated")).toBool());
        QCOMPARE(num(r.value(QStringLiteral("next_offset"))), qint64(2000));

        /* По умолчанию 200. */
        r = f.ok(QStringLiteral("changes"), obj({{QStringLiteral("signal"), cnt}}));
        QCOMPARE(r.value(QStringLiteral("changes")).toArray().size(), 200);
        QCOMPARE(num(r.value(QStringLiteral("total"))), qint64(3000));

        r = f.ok(QStringLiteral("changes"), obj({{QStringLiteral("signal"), cnt}, {QStringLiteral("offset"), 2500}, {QStringLiteral("limit"), 2000}}));
        QCOMPARE(r.value(QStringLiteral("changes")).toArray().size(), 500);
        QVERIFY(!r.value(QStringLiteral("truncated")).toBool());
        QCOMPARE(num(r.value(QStringLiteral("changes")).toArray()[0].toObject().value(QStringLiteral("value"))), qint64(2500));
    }

    void timelineMergesByTime()
    {
        Fixture f;
        QJsonObject r = f.ok(QStringLiteral("timeline"),
                             obj({{QStringLiteral("signals"), paths({kMode, kFlag})}, {QStringLiteral("from_us"), us(2)}, {QStringLiteral("to_us"), us(8)}}));
        const QJsonArray e = r.value(QStringLiteral("events")).toArray();

        /* MODE: 2 4 6 8; FLAG: 2 3 5 7; при равном времени - порядок аргумента signals. */
        const QVector<QPair<double, QString>> expected = {{2, kMode}, {2, kFlag}, {3, kFlag}, {4, kMode},
                                                         {5, kFlag}, {6, kMode}, {7, kFlag}, {8, kMode}};

        QCOMPARE(e.size(), expected.size());
        QCOMPARE(num(r.value(QStringLiteral("total"))), qint64(8));
        QVERIFY(!r.value(QStringLiteral("truncated")).toBool());

        for (int i = 0; i < expected.size(); i++) {
            QCOMPARE(num(e[i].toObject().value(QStringLiteral("t_us"))), us(expected[i].first));
            QCOMPARE(e[i].toObject().value(QStringLiteral("signal")).toString(), expected[i].second);
        }

        QCOMPARE(e[1].toObject().value(QStringLiteral("text")).toString(), QStringLiteral("0"));

        /* Обратный порядок аргументов меняет порядок при равных временах. */
        r = f.ok(QStringLiteral("timeline"),
                 obj({{QStringLiteral("signals"), paths({kFlag, kMode})}, {QStringLiteral("from_us"), us(2)}, {QStringLiteral("to_us"), us(2)}}));
        QCOMPARE(r.value(QStringLiteral("events")).toArray()[0].toObject().value(QStringLiteral("signal")).toString(), kFlag);

        /* Через перезапуск: события обеих эпох. */
        r = f.ok(QStringLiteral("timeline"),
                 obj({{QStringLiteral("signals"), paths({kMode, kTemp, kMsg})}, {QStringLiteral("from_us"), us(9)}, {QStringLiteral("to_us"), us(13)}}));
        QCOMPARE(r.value(QStringLiteral("events")).toArray().size(), 3);
        QCOMPARE(num(r.value(QStringLiteral("events")).toArray()[0].toObject().value(QStringLiteral("t_us"))), qint64(11 * kSec));
    }

    void timelineLimit()
    {
        Fixture f;

        f.addCounter(3000);

        QJsonObject r = f.ok(QStringLiteral("timeline"),
                             obj({{QStringLiteral("signals"), paths({QStringLiteral("T/G/CNT"), kFlag, kMode})},
                                  {QStringLiteral("from_us"), 0}, {QStringLiteral("to_us"), us(20)}, {QStringLiteral("limit"), 100000}}));
        QJsonArray e = r.value(QStringLiteral("events")).toArray();

        QCOMPARE(e.size(), 2000);
        QCOMPARE(num(r.value(QStringLiteral("total"))), qint64(3000 + 4 + 6));
        QVERIFY(r.value(QStringLiteral("truncated")).toBool());

        for (int i = 1; i < e.size(); i++) {
            QVERIFY(num(e[i - 1].toObject().value(QStringLiteral("t_us"))) <= num(e[i].toObject().value(QStringLiteral("t_us"))));
        }

        r = f.ok(QStringLiteral("timeline"),
                 obj({{QStringLiteral("signals"), paths({kFlag, kMode})}, {QStringLiteral("from_us"), 0}, {QStringLiteral("to_us"), us(20)}}));
        QCOMPARE(r.value(QStringLiteral("events")).toArray().size(), 10);

        QVERIFY(f.fail(QStringLiteral("timeline"), obj({{QStringLiteral("signals"), paths({kFlag})}, {QStringLiteral("from_us"), 0}}))
                    .contains(QStringLiteral("'to_us'")));
    }

    void findEnumByName()
    {
        Fixture f;
        const auto find = [&f](const QString &op, const QJsonValue &value, const QJsonObject &extra = QJsonObject()) {
            QJsonObject args = extra;

            args.insert(QStringLiteral("signal"), kMode);
            args.insert(QStringLiteral("op"), op);
            args.insert(QStringLiteral("value"), value);

            return f.ok(QStringLiteral("find"), args);
        };

        QJsonObject r = find(QStringLiteral("eq"), QStringLiteral("run"));
        QJsonArray m = r.value(QStringLiteral("matches")).toArray();

        /* RUN: 4..6; 8..9 (конец приёма эпохи); 11..12 после перезапуска - отдельный отрезок. */
        QCOMPARE(m.size(), 3);
        QVERIFY(!r.value(QStringLiteral("truncated")).toBool());
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("t_us"))), qint64(4 * kSec));
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("duration_us"))), qint64(2 * kSec));
        QCOMPARE(m[0].toObject().value(QStringLiteral("text")).toString(), QStringLiteral("RUN (1)"));
        QCOMPARE(num(m[1].toObject().value(QStringLiteral("t_us"))), qint64(8 * kSec));
        QCOMPARE(num(m[1].toObject().value(QStringLiteral("duration_us"))), qint64(1 * kSec));
        QCOMPARE(num(m[2].toObject().value(QStringLiteral("t_us"))), qint64(11 * kSec));
        QCOMPARE(num(m[2].toObject().value(QStringLiteral("duration_us"))), qint64(1 * kSec));

        /* Условие держится до конца данных: длительность null. */
        m = find(QStringLiteral("eq"), QStringLiteral("IDLE")).value(QStringLiteral("matches")).toArray();
        QCOMPARE(m.size(), 2);
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("duration_us"))), qint64(2 * kSec));
        QCOMPARE(num(m[1].toObject().value(QStringLiteral("t_us"))), qint64(12 * kSec));
        QVERIFY(m[1].toObject().value(QStringLiteral("duration_us")).isNull());
        QVERIFY(m[1].toObject().contains(QStringLiteral("duration_us")));

        /* ne и код числом. */
        QCOMPARE(find(QStringLiteral("ne"), QStringLiteral("RUN")).value(QStringLiteral("matches")).toArray().size(), 3);
        m = find(QStringLiteral("ge"), 2).value(QStringLiteral("matches")).toArray();
        QCOMPARE(m.size(), 1);
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("t_us"))), qint64(6 * kSec));
        QCOMPARE(find(QStringLiteral("eq"), 1).value(QStringLiteral("matches")).toArray().size(), 3);

        /* Окно: отрезок, начавшийся раньше окна, не считается; граница включена. */
        const QJsonObject w5 = obj({{QStringLiteral("from_us"), us(5)}});

        m = find(QStringLiteral("eq"), QStringLiteral("RUN"), w5).value(QStringLiteral("matches")).toArray();
        QCOMPARE(m.size(), 2);
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("t_us"))), qint64(8 * kSec));

        m = find(QStringLiteral("eq"), QStringLiteral("RUN"), obj({{QStringLiteral("from_us"), us(4)}, {QStringLiteral("to_us"), us(8)}}))
                .value(QStringLiteral("matches")).toArray();
        QCOMPARE(m.size(), 2);
        QCOMPARE(num(m[1].toObject().value(QStringLiteral("t_us"))), qint64(8 * kSec));

        m = find(QStringLiteral("eq"), QStringLiteral("RUN"), obj({{QStringLiteral("from_us"), us(4) + 1}, {QStringLiteral("to_us"), us(8) - 1}}))
                .value(QStringLiteral("matches")).toArray();
        QCOMPARE(m.size(), 0);

        /* Назад: от новых к старым. */
        r = find(QStringLiteral("eq"), QStringLiteral("RUN"), obj({{QStringLiteral("backward"), true}}));
        m = r.value(QStringLiteral("matches")).toArray();
        QCOMPARE(m.size(), 3);
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("t_us"))), qint64(11 * kSec));
        QCOMPARE(num(m[2].toObject().value(QStringLiteral("t_us"))), qint64(4 * kSec));
        QVERIFY(r.value(QStringLiteral("backward")).toBool());

        m = find(QStringLiteral("eq"), QStringLiteral("RUN"), obj({{QStringLiteral("backward"), true}, {QStringLiteral("to_us"), us(10)}}))
                .value(QStringLiteral("matches")).toArray();
        QCOMPARE(m.size(), 2);
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("t_us"))), qint64(8 * kSec));
    }

    void findLimitAndTruncated()
    {
        Fixture f;
        const QJsonObject base = obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("op"), QStringLiteral("eq")}, {QStringLiteral("value"), QStringLiteral("RUN")}});
        QJsonObject args = base;

        args.insert(QStringLiteral("limit"), 2);

        QJsonObject r = f.ok(QStringLiteral("find"), args);

        QCOMPARE(r.value(QStringLiteral("matches")).toArray().size(), 2);
        QVERIFY(r.value(QStringLiteral("truncated")).toBool());
        QCOMPARE(num(r.value(QStringLiteral("next_us"))), qint64(11 * kSec));

        args.insert(QStringLiteral("limit"), 3);
        r = f.ok(QStringLiteral("find"), args);
        QCOMPARE(r.value(QStringLiteral("matches")).toArray().size(), 3);
        QVERIFY(!r.value(QStringLiteral("truncated")).toBool());
        QVERIFY(!r.contains(QStringLiteral("next_us")));

        args.insert(QStringLiteral("limit"), 1);
        args.insert(QStringLiteral("backward"), true);
        r = f.ok(QStringLiteral("find"), args);
        QCOMPARE(num(r.value(QStringLiteral("matches")).toArray()[0].toObject().value(QStringLiteral("t_us"))), qint64(11 * kSec));
        QVERIFY(r.value(QStringLiteral("truncated")).toBool());
        QCOMPARE(num(r.value(QStringLiteral("next_us"))), qint64(8 * kSec));
    }

    void findNumbersAfterScale()
    {
        Fixture f;
        const auto find = [&f](const QString &op, const double value, const QJsonObject &extra = QJsonObject()) {
            QJsonObject args = extra;

            args.insert(QStringLiteral("signal"), kTemp);
            args.insert(QStringLiteral("op"), op);
            args.insert(QStringLiteral("value"), value);

            return f.ok(QStringLiteral("find"), args).value(QStringLiteral("matches")).toArray();
        };

        /* Значения 10, 20, 15, 30 | 5 C: сравнение в физических единицах, а не по коду. */
        QJsonArray m = find(QStringLiteral("gt"), 15);

        QCOMPARE(m.size(), 2);
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("t_us"))), qint64(4 * kSec));
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("value"))), qint64(200));
        QCOMPARE(m[0].toObject().value(QStringLiteral("text")).toString(), QStringLiteral("20 C"));
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("duration_us"))), qint64(2 * kSec));
        QCOMPARE(num(m[1].toObject().value(QStringLiteral("t_us"))), qint64(8 * kSec));

        /* Соседние значения, удовлетворяющие условию, - один отрезок: 20, 15, 30 > 12 держатся с 4 с до конца приёма. */
        m = find(QStringLiteral("gt"), 12);
        QCOMPARE(m.size(), 1);
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("t_us"))), qint64(4 * kSec));
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("duration_us"))), qint64(5 * kSec));

        /* le 15: 10 (2..4), 15 (6..8), 5 (11..13, до конца данных). */
        m = find(QStringLiteral("le"), 15);
        QCOMPARE(m.size(), 3);
        QCOMPARE(num(m[1].toObject().value(QStringLiteral("t_us"))), qint64(6 * kSec));
        QVERIFY(m[2].toObject().value(QStringLiteral("duration_us")).isNull());

        m = find(QStringLiteral("lt"), 15);
        QCOMPARE(m.size(), 2);

        m = find(QStringLiteral("ge"), 30);
        QCOMPARE(m.size(), 1);

        m = find(QStringLiteral("ne"), 20);
        QCOMPARE(m.size(), 3);

        m = find(QStringLiteral("le"), 15, obj({{QStringLiteral("from_us"), us(3)}, {QStringLiteral("to_us"), us(7)}}));
        QCOMPARE(m.size(), 1);
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("t_us"))), qint64(6 * kSec));

        /* Граница окна на самом начале отрезка. */
        m = find(QStringLiteral("le"), 15, obj({{QStringLiteral("from_us"), us(6)}, {QStringLiteral("to_us"), us(6)}}));
        QCOMPARE(m.size(), 1);
    }

    void findBoolTextAndErrors()
    {
        Fixture f;
        const auto args = [](const QString &signal, const QString &op, const QJsonValue &value) {
            return obj({{QStringLiteral("signal"), signal}, {QStringLiteral("op"), op}, {QStringLiteral("value"), value}});
        };

        /* Bool: 1 на 3..5 и 7..9. */
        QJsonArray m = f.ok(QStringLiteral("find"), args(kFlag, QStringLiteral("eq"), true)).value(QStringLiteral("matches")).toArray();

        QCOMPARE(m.size(), 2);
        QCOMPARE(num(m[1].toObject().value(QStringLiteral("t_us"))), qint64(7 * kSec));
        QCOMPARE(num(m[1].toObject().value(QStringLiteral("duration_us"))), qint64(2 * kSec));

        /* Текст. */
        m = f.ok(QStringLiteral("find"), args(kMsg, QStringLiteral("contains"), QStringLiteral("ERROR"))).value(QStringLiteral("matches")).toArray();
        QCOMPARE(m.size(), 1);
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("t_us"))), qint64(5 * kSec));
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("duration_us"))), qint64(3 * kSec));
        QCOMPARE(m[0].toObject().value(QStringLiteral("text")).toString(), QStringLiteral("error E42"));
        QVERIFY(!m[0].toObject().contains(QStringLiteral("value")));

        m = f.ok(QStringLiteral("find"), args(kMsg, QStringLiteral("eq"), QStringLiteral("idle"))).value(QStringLiteral("matches")).toArray();
        QCOMPARE(m.size(), 1);
        QCOMPARE(f.ok(QStringLiteral("find"), args(kMsg, QStringLiteral("ne"), QStringLiteral("idle"))).value(QStringLiteral("matches")).toArray().size(), 1);

        /* Ошибки. */
        QVERIFY(f.fail(QStringLiteral("find"), args(kMode, QStringLiteral("eq"), QStringLiteral("BOGUS"))).contains(QStringLiteral("Known names: ")));
        QVERIFY(f.fail(QStringLiteral("find"), args(kMode, QStringLiteral("gt"), QStringLiteral("RUN"))).contains(QStringLiteral("eq and ne")));
        QVERIFY(f.fail(QStringLiteral("find"), args(kTemp, QStringLiteral("contains"), QStringLiteral("1"))).contains(QStringLiteral("text signals")));
        QVERIFY(f.fail(QStringLiteral("find"), args(kTemp, QStringLiteral("gt"), QStringLiteral("hot"))).contains(QStringLiteral("number")));
        QVERIFY(f.fail(QStringLiteral("find"), args(kMsg, QStringLiteral("gt"), QStringLiteral("a"))).contains(QStringLiteral("eq, ne and contains")));
        QVERIFY(f.fail(QStringLiteral("find"), args(kMsg, QStringLiteral("eq"), 5)).contains(QStringLiteral("string")));
        QVERIFY(f.fail(QStringLiteral("find"), args(kTemp, QStringLiteral("like"), 5)).contains(QStringLiteral("Unknown op")));
        QVERIFY(f.fail(QStringLiteral("find"), obj({{QStringLiteral("signal"), kTemp}, {QStringLiteral("op"), QStringLiteral("eq")}})).contains(QStringLiteral("value")));
    }

    void findAfterRestartIsSeparate()
    {
        Fixture f;

        /* MODE == RUN держится на 8..9 и снова на 11..12; значение между ними неизвестно, отрезки не склеиваются. */
        const QJsonArray m = f.ok(QStringLiteral("find"),
                                  obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("op"), QStringLiteral("eq")}, {QStringLiteral("value"), 1}, {QStringLiteral("from_us"), us(7)}}))
                                 .value(QStringLiteral("matches")).toArray();

        QCOMPARE(m.size(), 2);
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("t_us"))), qint64(8 * kSec));
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("duration_us"))), qint64(1 * kSec));
        QCOMPARE(num(m[1].toObject().value(QStringLiteral("t_us"))), qint64(11 * kSec));
    }

    void durationsEnum()
    {
        Fixture f;
        const QJsonObject r = f.ok(QStringLiteral("durations"), obj({{QStringLiteral("signal"), kMode}}));
        const QJsonArray values = r.value(QStringLiteral("values")).toArray();
        const QJsonObject stays = r.value(QStringLiteral("stays")).toObject();

        /* Известно 9 с: IDLE 2+1, RUN 2+1+1, ERR 2. */
        QCOMPARE(num(r.value(QStringLiteral("known_us"))), qint64(9 * kSec));
        QCOMPARE(num(stays.value(QStringLiteral("count"))), qint64(6));
        QCOMPARE(num(stays.value(QStringLiteral("min_us"))), qint64(1 * kSec));
        QCOMPARE(num(stays.value(QStringLiteral("max_us"))), qint64(2 * kSec));
        QCOMPARE(values.size(), 3);

        /* По убыванию общего времени. */
        QCOMPARE(values[0].toObject().value(QStringLiteral("text")).toString(), QStringLiteral("RUN (1)"));
        QCOMPARE(num(values[0].toObject().value(QStringLiteral("count"))), qint64(3));
        QCOMPARE(num(values[0].toObject().value(QStringLiteral("total_us"))), qint64(4 * kSec));
        QCOMPARE(num(values[0].toObject().value(QStringLiteral("min_us"))), qint64(1 * kSec));
        QCOMPARE(num(values[0].toObject().value(QStringLiteral("max_us"))), qint64(2 * kSec));
        QCOMPARE(num(values[0].toObject().value(QStringLiteral("mean_us"))), qint64(1333333));
        QCOMPARE(values[1].toObject().value(QStringLiteral("text")).toString(), QStringLiteral("IDLE (0)"));
        QCOMPARE(num(values[1].toObject().value(QStringLiteral("mean_us"))), qint64(1500000));
        QCOMPARE(values[2].toObject().value(QStringLiteral("text")).toString(), QStringLiteral("ERR (2)"));

        const QJsonArray top = r.value(QStringLiteral("top")).toArray();

        QCOMPARE(top.size(), 6);
        QCOMPARE(num(top[0].toObject().value(QStringLiteral("t_us"))), qint64(2 * kSec));
        QCOMPARE(num(top[0].toObject().value(QStringLiteral("duration_us"))), qint64(2 * kSec));
        QCOMPARE(num(top[1].toObject().value(QStringLiteral("t_us"))), qint64(4 * kSec));
        QCOMPARE(num(top[5].toObject().value(QStringLiteral("t_us"))), qint64(12 * kSec));

        const QJsonArray top2 = f.ok(QStringLiteral("durations"), obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("top"), 2}}))
                                    .value(QStringLiteral("top")).toArray();

        QCOMPARE(top2.size(), 2);
        QCOMPARE(top2[1].toObject().value(QStringLiteral("text")).toString(), QStringLiteral("RUN (1)"));
    }

    void durationsClipsToWindow()
    {
        Fixture f;
        const QJsonObject r = f.ok(QStringLiteral("durations"),
                                   obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("from_us"), us(5)}, {QStringLiteral("to_us"), us(7)}}));
        const QJsonArray values = r.value(QStringLiteral("values")).toArray();

        QCOMPARE(num(r.value(QStringLiteral("known_us"))), qint64(2 * kSec));
        QCOMPARE(values.size(), 2);
        QCOMPARE(num(values[0].toObject().value(QStringLiteral("total_us"))), qint64(1 * kSec));
        QCOMPARE(num(r.value(QStringLiteral("top")).toArray()[0].toObject().value(QStringLiteral("t_us"))), qint64(5 * kSec));

        /* Окно в неизвестности. */
        const QJsonObject gap = f.ok(QStringLiteral("durations"),
                                     obj({{QStringLiteral("signal"), kMode}, {QStringLiteral("from_us"), us(9.2)}, {QStringLiteral("to_us"), us(10.8)}}));

        QCOMPARE(num(gap.value(QStringLiteral("known_us"))), qint64(0));
        QCOMPARE(num(gap.value(QStringLiteral("stays")).toObject().value(QStringLiteral("count"))), qint64(0));
        QCOMPARE(gap.value(QStringLiteral("top")).toArray().size(), 0);
    }

    void durationsManyValues()
    {
        Fixture f;

        f.addCounter(3000);

        const QJsonObject r = f.ok(QStringLiteral("durations"), obj({{QStringLiteral("signal"), QStringLiteral("T/G/CNT")}}));

        QVERIFY(!r.contains(QStringLiteral("values")));
        QVERIFY(r.contains(QStringLiteral("values_omitted")));
        QCOMPARE(num(r.value(QStringLiteral("stays")).toObject().value(QStringLiteral("count"))), qint64(3000));
        QCOMPARE(r.value(QStringLiteral("top")).toArray().size(), 10);

        /* Последний отсчёт держится до конца приёма эпохи (9 с): это самое долгое пребывание. */
        QCOMPARE(num(r.value(QStringLiteral("top")).toArray()[0].toObject().value(QStringLiteral("value"))), qint64(2999));

        /* Ровно 64 значения - ещё с разбивкой. */
        Fixture g;

        g.addCounter(64);
        QVERIFY(g.ok(QStringLiteral("durations"), obj({{QStringLiteral("signal"), QStringLiteral("T/G/CNT")}})).contains(QStringLiteral("values")));
    }

    void statsNumeric()
    {
        Fixture f;
        const QJsonObject r = f.ok(QStringLiteral("stats"), obj({{QStringLiteral("signal"), kTemp}}));

        QCOMPARE(r.value(QStringLiteral("kind")).toString(), QStringLiteral("unsigned"));
        QCOMPARE(r.value(QStringLiteral("unit")).toString(), QStringLiteral("C"));
        QCOMPARE(num(r.value(QStringLiteral("changes"))), qint64(5));
        QCOMPARE(num(r.value(QStringLiteral("known_us"))), qint64(9 * kSec));
        QCOMPARE(r.value(QStringLiteral("min")).toDouble(), 5.0);
        QCOMPARE(r.value(QStringLiteral("max")).toDouble(), 30.0);
        QVERIFY(std::fabs(r.value(QStringLiteral("mean")).toDouble() - 130.0 / 9.0) < 1e-9);

        /* Окно 4..6 с: 20 C на всём окне. */
        const QJsonObject w = f.ok(QStringLiteral("stats"), obj({{QStringLiteral("signal"), kTemp}, {QStringLiteral("from_us"), us(4)}, {QStringLiteral("to_us"), us(6)}}));

        QCOMPARE(w.value(QStringLiteral("min")).toDouble(), 20.0);
        QCOMPARE(w.value(QStringLiteral("max")).toDouble(), 20.0);
        QCOMPARE(w.value(QStringLiteral("mean")).toDouble(), 20.0);
        QCOMPARE(num(w.value(QStringLiteral("changes"))), qint64(2));

        /* Окно без известных значений. */
        const QJsonObject none = f.ok(QStringLiteral("stats"), obj({{QStringLiteral("signal"), kTemp}, {QStringLiteral("from_us"), us(9.5)}, {QStringLiteral("to_us"), us(10.5)}}));

        QVERIFY(!none.contains(QStringLiteral("min")));
        QCOMPARE(num(none.value(QStringLiteral("known_us"))), qint64(0));
        QCOMPARE(num(none.value(QStringLiteral("changes"))), qint64(0));
    }

    void statsNonNumeric()
    {
        Fixture f;
        QJsonObject r = f.ok(QStringLiteral("stats"), obj({{QStringLiteral("signal"), kMode}}));

        QCOMPARE(num(r.value(QStringLiteral("changes"))), qint64(6));
        QCOMPARE(num(r.value(QStringLiteral("distinct"))), qint64(3));
        QVERIFY(!r.contains(QStringLiteral("min")));

        r = f.ok(QStringLiteral("stats"), obj({{QStringLiteral("signal"), kMsg}}));
        QCOMPARE(num(r.value(QStringLiteral("distinct"))), qint64(3));

        r = f.ok(QStringLiteral("stats"), obj({{QStringLiteral("signal"), kFlag}}));
        QCOMPARE(r.value(QStringLiteral("min")).toDouble(), 0.0);
        QCOMPARE(r.value(QStringLiteral("max")).toDouble(), 1.0);
        QVERIFY(std::fabs(r.value(QStringLiteral("mean")).toDouble() - 4.0 / 7.0) < 1e-9);
    }

    void floatSignal()
    {
        Fixture f;
        const int id = f.registry.defineSignal(f.group, QStringLiteral("V"), ValueKind::Float, 32, nullptr);

        f.sample(id, 2, encodeDouble(1.5));
        f.sample(id, 4, encodeDouble(-2.25));

        const QJsonObject r = f.ok(QStringLiteral("value_at"), obj({{QStringLiteral("signals"), paths({QStringLiteral("T/G/V")})}, {QStringLiteral("time_us"), us(5)}}));
        const QJsonObject v = r.value(QStringLiteral("values")).toArray()[0].toObject();

        QCOMPARE(v.value(QStringLiteral("value")).toDouble(), -2.25);
        QCOMPARE(v.value(QStringLiteral("text")).toString(), QStringLiteral("-2.25"));

        const QJsonArray m = f.ok(QStringLiteral("find"), obj({{QStringLiteral("signal"), QStringLiteral("T/G/V")}, {QStringLiteral("op"), QStringLiteral("lt")}, {QStringLiteral("value"), 0}}))
                                 .value(QStringLiteral("matches")).toArray();

        QCOMPARE(m.size(), 1);
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("t_us"))), qint64(4 * kSec));

        const QJsonObject s = f.ok(QStringLiteral("stats"), obj({{QStringLiteral("signal"), QStringLiteral("T/G/V")}}));

        QCOMPARE(s.value(QStringLiteral("min")).toDouble(), -2.25);
        QCOMPARE(s.value(QStringLiteral("max")).toDouble(), 1.5);
    }

    void largeSeriesIsReadByBinarySearch()
    {
        Fixture f;
        const int id = f.registry.defineSignal(f.group, QStringLiteral("BIG"), ValueKind::Unsigned, 32, nullptr);
        constexpr int n = 400000;
        SignalSeries &series = f.registry.signal(id).series;

        /* 400 000 отсчётов в эпохе 0: 2 мкс на отсчёт от 1 с. */
        for (int i = 0; i < n; i++) {
            series.append(kSec + i * 2, kSec + i * 2, i, f.gen0);
        }

        const QString path = QStringLiteral("T/G/BIG");
        const QJsonObject c = f.ok(QStringLiteral("changes"),
                                   obj({{QStringLiteral("signal"), path}, {QStringLiteral("from_us"), kSec + 600000}, {QStringLiteral("to_us"), kSec + 600009}}));

        QCOMPARE(num(c.value(QStringLiteral("total"))), qint64(5));
        QCOMPARE(num(c.value(QStringLiteral("changes")).toArray()[0].toObject().value(QStringLiteral("value"))), qint64(300000));

        QJsonArray m = f.ok(QStringLiteral("find"), obj({{QStringLiteral("signal"), path}, {QStringLiteral("op"), QStringLiteral("ge")}, {QStringLiteral("value"), 399990}, {QStringLiteral("limit"), 1}}))
                           .value(QStringLiteral("matches")).toArray();

        QCOMPARE(num(m[0].toObject().value(QStringLiteral("value"))), qint64(399990));

        m = f.ok(QStringLiteral("find"), obj({{QStringLiteral("signal"), path}, {QStringLiteral("op"), QStringLiteral("lt")}, {QStringLiteral("value"), 10}, {QStringLiteral("backward"), true}, {QStringLiteral("limit"), 1}}))
                .value(QStringLiteral("matches")).toArray();
        QVERIFY(m.isEmpty() == false);

        /* Условие, выполняющееся на всей истории, - один отрезок, начавшийся в нуле. */
        m = f.ok(QStringLiteral("find"), obj({{QStringLiteral("signal"), path}, {QStringLiteral("op"), QStringLiteral("ge")}, {QStringLiteral("value"), 0}}))
                .value(QStringLiteral("matches")).toArray();
        QCOMPARE(m.size(), 1);
        QCOMPARE(num(m[0].toObject().value(QStringLiteral("t_us"))), qint64(kSec));
    }

    void marksReadAndAdd()
    {
        Fixture f;
        Mark user;

        user.start = user.end = us(5);
        user.text = QStringLiteral("залипание");
        user.signal = kMode;
        f.marks.add(user);
        f.marks.setNote(QStringLiteral("note"));

        QJsonObject r = f.ok(QStringLiteral("list_marks"));
        QJsonArray marks = r.value(QStringLiteral("marks")).toArray();

        QCOMPARE(r.value(QStringLiteral("note")).toString(), QStringLiteral("note"));
        QCOMPARE(marks.size(), 1);
        QCOMPARE(marks[0].toObject().value(QStringLiteral("kind")).toString(), QStringLiteral("point"));
        QCOMPARE(marks[0].toObject().value(QStringLiteral("author")).toString(), QStringLiteral("user"));
        QCOMPARE(marks[0].toObject().value(QStringLiteral("signal")).toString(), kMode);
        QCOMPARE(num(marks[0].toObject().value(QStringLiteral("duration_us"))), qint64(0));

        r = f.ok(QStringLiteral("add_mark"), obj({{QStringLiteral("kind"), QStringLiteral("point")}, {QStringLiteral("start_us"), us(3)}, {QStringLiteral("text"), QStringLiteral("начало")}}));

        const int pointId = int(num(r.value(QStringLiteral("id"))));
        const Mark *point = f.marks.find(pointId);

        QVERIFY(point);
        QVERIFY(!point->interval);
        QCOMPARE(point->author, MarkAuthor::Agent);
        QCOMPARE(point->start, us(3));
        QCOMPARE(point->end, us(3));
        QCOMPARE(point->text, QStringLiteral("начало"));

        r = f.ok(QStringLiteral("add_mark"),
                 obj({{QStringLiteral("kind"), QStringLiteral("interval")}, {QStringLiteral("start_us"), us(4)}, {QStringLiteral("end_us"), us(6)},
                      {QStringLiteral("signal"), kMode}, {QStringLiteral("text"), QStringLiteral("сбой")}}));

        const Mark *interval = f.marks.find(int(num(r.value(QStringLiteral("id")))));

        QVERIFY(interval);
        QVERIFY(interval->interval);
        QCOMPARE(interval->end, us(6));
        QCOMPARE(interval->signal, kMode);

        marks = f.ok(QStringLiteral("list_marks")).value(QStringLiteral("marks")).toArray();
        QCOMPARE(marks.size(), 3);

        /* По возрастанию начала: точка агента (3 с), интервал агента (4..6 с), метка пользователя (5 с). */
        QCOMPARE(marks[0].toObject().value(QStringLiteral("author")).toString(), QStringLiteral("agent"));
        QCOMPARE(marks[1].toObject().value(QStringLiteral("kind")).toString(), QStringLiteral("interval"));
        QCOMPARE(num(marks[1].toObject().value(QStringLiteral("duration_us"))), qint64(2 * kSec));
        QCOMPARE(marks[2].toObject().value(QStringLiteral("author")).toString(), QStringLiteral("user"));
    }

    void addMarkValidates()
    {
        Fixture f;
        const auto args = [](const QString &kind, const QJsonValue &start, const QJsonValue &end, const QString &text) {
            QJsonObject o = obj({{QStringLiteral("kind"), kind}, {QStringLiteral("text"), text}});

            if (!start.isUndefined()) {
                o.insert(QStringLiteral("start_us"), start);
            }

            if (!end.isUndefined()) {
                o.insert(QStringLiteral("end_us"), end);
            }

            return o;
        };

        QVERIFY(f.fail(QStringLiteral("add_mark"), args(QStringLiteral("interval"), 5, QJsonValue(QJsonValue::Undefined), QStringLiteral("x"))).contains(QStringLiteral("'end_us'")));
        QVERIFY(f.fail(QStringLiteral("add_mark"), args(QStringLiteral("interval"), 5, 4, QStringLiteral("x"))).contains(QStringLiteral("end_us")));
        QVERIFY(f.fail(QStringLiteral("add_mark"), args(QStringLiteral("blob"), 5, QJsonValue(QJsonValue::Undefined), QStringLiteral("x"))).contains(QStringLiteral("'kind'")));
        QVERIFY(f.fail(QStringLiteral("add_mark"), args(QStringLiteral("point"), QJsonValue(QJsonValue::Undefined), QJsonValue(QJsonValue::Undefined), QStringLiteral("x"))).contains(QStringLiteral("'start_us'")));
        QVERIFY(f.fail(QStringLiteral("add_mark"), args(QStringLiteral("point"), 5, QJsonValue(QJsonValue::Undefined), QStringLiteral("  "))).contains(QStringLiteral("'text'")));

        QJsonObject withSignal = args(QStringLiteral("point"), 5, QJsonValue(QJsonValue::Undefined), QStringLiteral("x"));

        withSignal.insert(QStringLiteral("signal"), QStringLiteral("T/G/NOPE"));
        QVERIFY(f.fail(QStringLiteral("add_mark"), withSignal).contains(QStringLiteral("Unknown signal")));
        QVERIFY(f.marks.marks().isEmpty());
    }

    void marksPermissions()
    {
        Fixture f;
        Mark user;

        user.start = user.end = us(5);
        user.text = QStringLiteral("моя");

        const int userId = f.marks.add(user);
        const int agentId = int(num(f.ok(QStringLiteral("add_mark"), obj({{QStringLiteral("kind"), QStringLiteral("point")}, {QStringLiteral("start_us"), us(1)}, {QStringLiteral("text"), QStringLiteral("моя агента")}}))
                                      .value(QStringLiteral("id"))));

        /* Метка пользователя доступна только на чтение. */
        QVERIFY(f.fail(QStringLiteral("update_mark"), obj({{QStringLiteral("id"), userId}, {QStringLiteral("text"), QStringLiteral("правка")}}))
                    .contains(QStringLiteral("marks created by the user are read-only")));
        QVERIFY(f.fail(QStringLiteral("remove_mark"), obj({{QStringLiteral("id"), userId}})).contains(QStringLiteral("marks created by the user are read-only")));
        QCOMPARE(f.marks.find(userId)->text, QStringLiteral("моя"));

        /* Метки агента меняются. */
        QJsonObject r = f.ok(QStringLiteral("update_mark"), obj({{QStringLiteral("id"), agentId}, {QStringLiteral("text"), QStringLiteral("новый текст")}, {QStringLiteral("start_us"), us(2)}, {QStringLiteral("signal"), kTemp}}));

        QCOMPARE(r.value(QStringLiteral("text")).toString(), QStringLiteral("новый текст"));
        QCOMPARE(f.marks.find(agentId)->start, us(2));
        QCOMPARE(f.marks.find(agentId)->end, us(2));
        QCOMPARE(f.marks.find(agentId)->signal, kTemp);

        r = f.ok(QStringLiteral("update_mark"), obj({{QStringLiteral("id"), agentId}, {QStringLiteral("signal"), QString()}}));
        QVERIFY(f.marks.find(agentId)->signal.isEmpty());
        QCOMPARE(f.marks.find(agentId)->text, QStringLiteral("новый текст"));

        QVERIFY(f.fail(QStringLiteral("update_mark"), obj({{QStringLiteral("id"), agentId}, {QStringLiteral("end_us"), us(9)}})).contains(QStringLiteral("point")));
        QVERIFY(f.fail(QStringLiteral("update_mark"), obj({{QStringLiteral("id"), agentId}})).contains(QStringLiteral("Nothing to update")));
        QVERIFY(f.fail(QStringLiteral("update_mark"), obj({{QStringLiteral("id"), 999}, {QStringLiteral("text"), QStringLiteral("a")}})).contains(QStringLiteral("No mark with id 999")));
        QVERIFY(f.fail(QStringLiteral("update_mark"), obj({{QStringLiteral("text"), QStringLiteral("a")}})).contains(QStringLiteral("'id'")));
        QVERIFY(f.fail(QStringLiteral("update_mark"), obj({{QStringLiteral("id"), agentId}, {QStringLiteral("signal"), QStringLiteral("X")}})).contains(QStringLiteral("Unknown signal")));

        r = f.ok(QStringLiteral("remove_mark"), obj({{QStringLiteral("id"), agentId}}));
        QCOMPARE(num(r.value(QStringLiteral("removed"))), qint64(agentId));
        QVERIFY(!f.marks.find(agentId));
        QVERIFY(f.marks.find(userId));
        QVERIFY(f.fail(QStringLiteral("remove_mark"), obj({{QStringLiteral("id"), agentId}})).contains(QStringLiteral("No mark")));
    }

    void updateIntervalMark()
    {
        Fixture f;
        const int id = int(num(f.ok(QStringLiteral("add_mark"),
                                     obj({{QStringLiteral("kind"), QStringLiteral("interval")}, {QStringLiteral("start_us"), us(4)}, {QStringLiteral("end_us"), us(6)}, {QStringLiteral("text"), QStringLiteral("i")}}))
                                    .value(QStringLiteral("id"))));

        f.ok(QStringLiteral("update_mark"), obj({{QStringLiteral("id"), id}, {QStringLiteral("end_us"), us(8)}}));
        QCOMPARE(f.marks.find(id)->start, us(4));
        QCOMPARE(f.marks.find(id)->end, us(8));

        QVERIFY(f.fail(QStringLiteral("update_mark"), obj({{QStringLiteral("id"), id}, {QStringLiteral("start_us"), us(9)}})).contains(QStringLiteral("end_us")));
        QCOMPARE(f.marks.find(id)->start, us(4));

        f.ok(QStringLiteral("update_mark"), obj({{QStringLiteral("id"), id}, {QStringLiteral("start_us"), us(1)}, {QStringLiteral("end_us"), us(2)}}));
        QCOMPARE(f.marks.find(id)->end, us(2));
        QVERIFY(f.marks.find(id)->interval);
    }

    void showEmitsRequest()
    {
        Fixture f;
        QVector<QPair<TimeUs, TimeUs>> shown;

        connect(&f.query, &CaptureQuery::showRequested, this, [&shown](const TimeUs from, const TimeUs to) { shown.append({from, to}); });

        QJsonObject r = f.ok(QStringLiteral("show"), obj({{QStringLiteral("time_us"), us(5)}}));

        QCOMPARE(shown.size(), 1);
        QCOMPARE(shown[0].first, us(5));
        QCOMPARE(shown[0].second, us(5));
        QCOMPARE(num(r.value(QStringLiteral("shown")).toObject().value(QStringLiteral("from_us"))), qint64(5 * kSec));

        f.ok(QStringLiteral("show"), obj({{QStringLiteral("from_us"), us(2)}, {QStringLiteral("to_us"), us(4)}}));
        QCOMPARE(shown.size(), 2);
        QCOMPARE(shown[1].first, us(2));
        QCOMPARE(shown[1].second, us(4));

        Mark m;

        m.interval = true;
        m.start = us(6);
        m.end = us(7);
        m.text = QStringLiteral("m");

        const int id = f.marks.add(m);

        f.ok(QStringLiteral("show"), obj({{QStringLiteral("mark_id"), id}}));
        QCOMPARE(shown.size(), 3);
        QCOMPARE(shown[2].first, us(6));
        QCOMPARE(shown[2].second, us(7));

        /* Ошибки ничего не просят у окна. */
        QVERIFY(f.fail(QStringLiteral("show")).contains(QStringLiteral("exactly one")));
        QVERIFY(f.fail(QStringLiteral("show"), obj({{QStringLiteral("time_us"), 1}, {QStringLiteral("mark_id"), id}})).contains(QStringLiteral("exactly one")));
        QVERIFY(f.fail(QStringLiteral("show"), obj({{QStringLiteral("from_us"), 1}})).contains(QStringLiteral("to_us")));
        QVERIFY(f.fail(QStringLiteral("show"), obj({{QStringLiteral("from_us"), 5}, {QStringLiteral("to_us"), 1}})).contains(QStringLiteral("from_us")));
        QVERIFY(f.fail(QStringLiteral("show"), obj({{QStringLiteral("mark_id"), 77}})).contains(QStringLiteral("No mark")));
        QCOMPARE(shown.size(), 3);
    }

    void exportCsv()
    {
        Fixture f;
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        const QString path = dir.filePath(QStringLiteral("out.csv"));
        const auto read = [&path] {
            QFile file(path);

            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };

        /* По умолчанию: длинная форма, ',' и '.', без BOM; первая строка участка - состояние на from_us. */
        QJsonObject r = f.ok(QStringLiteral("export_csv"), obj({{QStringLiteral("signals"), paths({kMode, kTemp})},
                                                                {QStringLiteral("path"), path},
                                                                {QStringLiteral("from_us"), us(5)},
                                                                {QStringLiteral("to_us"), us(9)}}));

        QCOMPARE(num(r.value(QStringLiteral("rows"))), qint64(6));
        QCOMPARE(r.value(QStringLiteral("path")).toString(), QDir::toNativeSeparators(path));
        QCOMPARE(r.value(QStringLiteral("form")).toString(), QStringLiteral("long"));
        QVERIFY(num(r.value(QStringLiteral("bytes"))) > 0);
        QCOMPARE(read(), QByteArray("\"time, s\",signal,value,unit\r\n"
                                    "5.000000,T/G/MODE,RUN,\r\n"
                                    "5.000000,T/G/TEMP,20,C\r\n"
                                    "6.000000,T/G/MODE,ERR,\r\n"
                                    "6.000000,T/G/TEMP,15,C\r\n"
                                    "8.000000,T/G/MODE,RUN,\r\n"
                                    "8.000000,T/G/TEMP,30,C\r\n"));

        /* Широкая форма и свои разделители; после перезапуска значения TEMP нет до нового отсчёта. */
        r = f.ok(QStringLiteral("export_csv"), obj({{QStringLiteral("signals"), paths({kMode, kTemp})},
                                                    {QStringLiteral("path"), path},
                                                    {QStringLiteral("from_us"), us(8)},
                                                    {QStringLiteral("form"), QStringLiteral("wide")},
                                                    {QStringLiteral("separator"), QStringLiteral(";")},
                                                    {QStringLiteral("decimal"), QStringLiteral(",")},
                                                    {QStringLiteral("raw"), true},
                                                    {QStringLiteral("bom"), true}}));

        QCOMPARE(num(r.value(QStringLiteral("rows"))), qint64(3));
        QCOMPARE(read(), QByteArray("\xEF\xBB\xBF" "time, s;T/G/MODE;T/G/MODE, raw;T/G/TEMP, C;T/G/TEMP, raw\r\n"
                                    "8,000000;RUN;1;30;300\r\n"
                                    "11,000000;RUN;1;5;50\r\n"
                                    "12,000000;IDLE;0;5;50\r\n"));

        /* Путь - только абсолютный и только .csv; ошибка файла не оставляет. */
        QFile::remove(path);
        QVERIFY(f.fail(QStringLiteral("export_csv"), obj({{QStringLiteral("signals"), paths({kMode})}, {QStringLiteral("path"), QStringLiteral("out.csv")}}))
                    .contains(QStringLiteral("absolute")));
        QVERIFY(f.fail(QStringLiteral("export_csv"), obj({{QStringLiteral("signals"), paths({kMode})}, {QStringLiteral("path"), dir.filePath(QStringLiteral("out.txt"))}}))
                    .contains(QStringLiteral(".csv")));
        QVERIFY(f.fail(QStringLiteral("export_csv"), obj({{QStringLiteral("signals"), paths({kMode})}})).contains(QStringLiteral("path")));
        QVERIFY(f.fail(QStringLiteral("export_csv"), obj({{QStringLiteral("signals"), paths({QStringLiteral("T/G/NOPE")})}, {QStringLiteral("path"), path}}))
                    .contains(QStringLiteral("Unknown signal")));
        QVERIFY(f.fail(QStringLiteral("export_csv"), obj({{QStringLiteral("signals"), paths({kMode})}, {QStringLiteral("path"), path},
                                                          {QStringLiteral("form"), QStringLiteral("tall")}}))
                    .contains(QStringLiteral("form")));
        QVERIFY(f.fail(QStringLiteral("export_csv"), obj({{QStringLiteral("signals"), paths({kMode})}, {QStringLiteral("path"), path},
                                                          {QStringLiteral("separator"), QStringLiteral(",")}, {QStringLiteral("decimal"), QStringLiteral(",")}}))
                    .contains(QStringLiteral("differ")));
        QVERIFY(f.fail(QStringLiteral("export_csv"), obj({{QStringLiteral("signals"), paths({kMode})},
                                                          {QStringLiteral("path"), dir.filePath(QStringLiteral("no/dir/out.csv"))}}))
                    .contains(QStringLiteral("failed")));
        QVERIFY(!QFile::exists(path));

        /* Пока идёт приём, инструмент не работает и файла не пишет. */
        f.query.setBlocked(QStringLiteral("Capture is running"));
        QCOMPARE(f.fail(QStringLiteral("export_csv"), obj({{QStringLiteral("signals"), paths({kMode})}, {QStringLiteral("path"), path}})),
                 QStringLiteral("Capture is running"));
        QVERIFY(!QFile::exists(path));
    }
};

QTEST_GUILESS_MAIN(TestQuery)
#include "tst_query.moc"
