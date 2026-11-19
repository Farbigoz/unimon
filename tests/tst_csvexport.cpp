#include "unimon/core/csvexport.h"

#include <QBuffer>
#include <QDateTime>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>
#include <limits>

using namespace um;

namespace {

constexpr TimeUs kSec = 1000000;

TimeUs us(const double sec)
{
    return static_cast<TimeUs>(std::llround(sec * 1e6));
}

/*
 * Захват из одного устройства T/G (часы - как в tst_query).
 *   Эпоха 0: пакеты на 1..9 с, приём [1 с, 9 с]; время устройства совпадает с осью.
 *   Перезапуск. Эпоха 1: пакеты на 10..13 с, приём [10 с, 13 с], сдвиг 9,5 с.
 *   Захват остановлен на 20 с.
 *
 *   MODE (enum IDLE/RUN/ERR): 2 с IDLE, 4 с RUN (по времени устройства 3,8 с), 6 с ERR | 11 с RUN
 *   ADC  (signed, 0,5 mV на код): 2 с 10, 5 с 21 | 12 с 4
 *   MSG  (текст): 3 с "a;b", 7 с say "hi"
 */
struct Fixture {
    Registry registry;
    int group = 0;
    quint32 gen0 = 0;
    quint32 gen1 = 0;
    int mode = 0;
    int adc = 0;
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

        SignalDesc adcDesc;

        adcDesc.kind = ValueKind::Signed;
        adcDesc.bitWidth = 16;
        adcDesc.unit = QStringLiteral("mV");
        adcDesc.scale = 0.5;
        adc = registry.defineSignal(group, QStringLiteral("ADC"), adcDesc);
        msg = registry.defineSignal(group, QStringLiteral("MSG"), ValueKind::Text, 0, nullptr);

        sample(mode, 2, 0);
        sample(mode, 4, 1, 3.8);
        sample(mode, 6, 2);
        sample(mode, 11, 1);

        sample(adc, 2, 10);
        sample(adc, 5, 21);
        sample(adc, 12, 4);

        text(3, QStringLiteral("a;b"));
        text(7, QStringLiteral("say \"hi\""));
    }

    /* Отсчёт, принятый в pcSec; по часам устройства - в devSec (по умолчанию тогда же) на оси. */
    void sample(const int id, const double pcSec, const qint64 value, const double devSec = -1)
    {
        const TimeUs pc = us(pcSec);
        const bool second = pc >= 10 * kSec;
        const TimeUs axis = (devSec < 0) ? pc : us(devSec);

        registry.signal(id).series.append(pc, second ? axis - 9500000 : axis, value, second ? gen1 : gen0);
    }

    void text(const double sec, const QString &s) { sample(msg, sec, registry.signal(msg).texts->intern(s)); }

    int define(const QString &name, const SignalDesc &desc) { return registry.defineSignal(group, name, desc); }

    CsvExportOptions options(const QStringList &names = {QStringLiteral("MODE"), QStringLiteral("ADC"), QStringLiteral("MSG")})
    {
        CsvExportOptions o;

        for (const QString &n : names) {
            o.signalPaths.append(QStringLiteral("T/G/") + n);
        }

        o.bom = false;

        return o;
    }

    /* Экспорт в память; строки без перевода строки. */
    QStringList lines(const CsvExportOptions &o, CsvExportResult *result = nullptr)
    {
        QBuffer buffer;

        buffer.open(QIODevice::WriteOnly);

        const CsvExportResult r = exportCsv(registry, o, &buffer);

        if (result) {
            *result = r;
        }

        if (!r.ok) {
            return {QStringLiteral("error: ") + r.error};
        }

        const QString text = QString::fromUtf8(buffer.data());

        if (!text.endsWith(QStringLiteral("\r\n"))) {
            return {QStringLiteral("no CRLF at the end")};
        }

        return text.left(text.size() - 2).split(QStringLiteral("\r\n"));
    }
};

} // namespace

class TestCsvExport : public QObject
{
    Q_OBJECT

private slots:
    void wideWholeCapture()
    {
        Fixture f;
        CsvExportResult r;
        const QStringList lines = f.lines(f.options(), &r);

        /* Значения протянуты вперёд; после перезапуска старые значения не тянутся: до новых - пусто. */
        const QStringList expected = {
            QStringLiteral("time, s;T/G/MODE;T/G/ADC, mV;T/G/MSG"),
            QStringLiteral("2,000000;IDLE;5;"),
            QStringLiteral("3,000000;IDLE;5;\"a;b\""),
            QStringLiteral("3,800000;RUN;5;\"a;b\""),
            QStringLiteral("5,000000;RUN;10,5;\"a;b\""),
            QStringLiteral("6,000000;ERR;10,5;\"a;b\""),
            QStringLiteral("7,000000;ERR;10,5;\"say \"\"hi\"\"\""),
            QStringLiteral("11,000000;RUN;;"),
            QStringLiteral("12,000000;RUN;2;"),
        };

        QCOMPARE(lines, expected);
        QVERIFY(r.ok);
        QCOMPARE(r.rows, qint64(8));
    }

    void longWholeCapture()
    {
        Fixture f;
        CsvExportOptions o = f.options();

        o.form = CsvForm::Long;

        CsvExportResult r;
        const QStringList lines = f.lines(o, &r);

        /* Смены всех сигналов вперемешку по времени; в один момент - в порядке сигналов. */
        const QStringList expected = {
            QStringLiteral("time, s;signal;value;unit"),
            QStringLiteral("2,000000;T/G/MODE;IDLE;"),
            QStringLiteral("2,000000;T/G/ADC;5;mV"),
            QStringLiteral("3,000000;T/G/MSG;\"a;b\";"),
            QStringLiteral("3,800000;T/G/MODE;RUN;"),
            QStringLiteral("5,000000;T/G/ADC;10,5;mV"),
            QStringLiteral("6,000000;T/G/MODE;ERR;"),
            QStringLiteral("7,000000;T/G/MSG;\"say \"\"hi\"\"\";"),
            QStringLiteral("11,000000;T/G/MODE;RUN;"),
            QStringLiteral("12,000000;T/G/ADC;2;mV"),
        };

        QCOMPARE(lines, expected);
        QCOMPARE(r.rows, qint64(9));
    }

    /* Первая строка участка - состояние на его начало; конец участка включён. */
    void rangeStartsWithState()
    {
        Fixture f;
        CsvExportOptions o = f.options();

        o.from = us(5.5);
        o.to = us(11);

        QCOMPARE(f.lines(o), QStringList({
                                 QStringLiteral("time, s;T/G/MODE;T/G/ADC, mV;T/G/MSG"),
                                 QStringLiteral("5,500000;RUN;10,5;\"a;b\""),
                                 QStringLiteral("6,000000;ERR;10,5;\"a;b\""),
                                 QStringLiteral("7,000000;ERR;10,5;\"say \"\"hi\"\"\""),
                                 QStringLiteral("11,000000;RUN;;"),
                             }));

        o.form = CsvForm::Long;
        QCOMPARE(f.lines(o), QStringList({
                                 QStringLiteral("time, s;signal;value;unit"),
                                 QStringLiteral("5,500000;T/G/MODE;RUN;"),
                                 QStringLiteral("5,500000;T/G/ADC;10,5;mV"),
                                 QStringLiteral("5,500000;T/G/MSG;\"a;b\";"),
                                 QStringLiteral("6,000000;T/G/MODE;ERR;"),
                                 QStringLiteral("7,000000;T/G/MSG;\"say \"\"hi\"\"\";"),
                                 QStringLiteral("11,000000;T/G/MODE;RUN;"),
                             }));

        /* Смена ровно на начале участка входит в строку состояния и второй раз не пишется. */
        o.form = CsvForm::Wide;
        o.from = us(6);
        o.to = us(6);
        QCOMPARE(f.lines(o), QStringList({QStringLiteral("time, s;T/G/MODE;T/G/ADC, mV;T/G/MSG"),
                                          QStringLiteral("6,000000;ERR;10,5;\"a;b\"")}));
    }

    /* После конца приёма старой эпохи и до первого отсчёта новой значение неизвестно. */
    void emptyAfterRestart()
    {
        Fixture f;
        CsvExportOptions o = f.options();

        o.from = us(9.5);

        QCOMPARE(f.lines(o), QStringList({
                                 QStringLiteral("time, s;T/G/MODE;T/G/ADC, mV;T/G/MSG"),
                                 QStringLiteral("9,500000;;;"),
                                 QStringLiteral("11,000000;RUN;;"),
                                 QStringLiteral("12,000000;RUN;2;"),
                             }));

        o.form = CsvForm::Long;
        QCOMPARE(f.lines(o), QStringList({
                                 QStringLiteral("time, s;signal;value;unit"),
                                 QStringLiteral("9,500000;T/G/MODE;;"),
                                 QStringLiteral("9,500000;T/G/ADC;;mV"),
                                 QStringLiteral("9,500000;T/G/MSG;;"),
                                 QStringLiteral("11,000000;T/G/MODE;RUN;"),
                                 QStringLiteral("12,000000;T/G/ADC;2;mV"),
                             }));

        /* На самом конце приёма эпохи значение ещё известно (как на графике). */
        o.form = CsvForm::Wide;
        o.from = us(9);
        o.to = us(9);
        QCOMPARE(f.lines(o).last(), QStringLiteral("9,000000;ERR;10,5;\"say \"\"hi\"\"\""));
    }

    /* Время устройств и время ПК: отсчёт, записанный устройством раньше приёма. */
    void deviceAndPcTime()
    {
        Fixture f;
        CsvExportOptions o = f.options({QStringLiteral("MODE")});

        QCOMPARE(f.lines(o).at(2), QStringLiteral("3,800000;RUN"));

        o.timeMode = TimeMode::Pc;
        QCOMPARE(f.lines(o).at(2), QStringLiteral("4,000000;RUN"));

        /* Участок - тоже на оси выбранного режима. */
        o.from = us(3.9);
        QCOMPARE(f.lines(o).at(1), QStringLiteral("3,900000;IDLE"));

        o.timeMode = TimeMode::Device;
        QCOMPARE(f.lines(o).at(1), QStringLiteral("3,900000;RUN"));
    }

    void wallClockColumn()
    {
        Fixture f;
        const QDateTime origin(QDate(2026, 11, 19), QTime(14, 32, 5, 250));

        f.registry.setOriginWallMs(origin.toMSecsSinceEpoch());

        CsvExportOptions o = f.options({QStringLiteral("MODE")});

        o.time = CsvTime::Wall;
        QCOMPARE(f.lines(o).mid(0, 3), QStringList({QStringLiteral("wall time;T/G/MODE"),
                                                    QStringLiteral("2026-11-19 14:32:07,250;IDLE"),
                                                    QStringLiteral("2026-11-19 14:32:09,050;RUN")}));

        o.time = CsvTime::Both;
        o.separator = QLatin1Char(',');
        o.decimal = QLatin1Char('.');
        QCOMPARE(f.lines(o).mid(0, 2), QStringList({QStringLiteral("\"time, s\",wall time,T/G/MODE"),
                                                    QStringLiteral("2.000000,2026-11-19 14:32:07.250,IDLE")}));

        /* Через полночь - следующая дата. */
        f.registry.setOriginWallMs(QDateTime(QDate(2026, 11, 19), QTime(23, 59, 59, 0)).toMSecsSinceEpoch());
        o.time = CsvTime::Wall;
        QCOMPARE(f.lines(o).at(1), QStringLiteral("2026-11-20 00:00:01.000,IDLE"));

        /* Начало захвата по календарю неизвестно: ячейки пусты. */
        f.registry.setOriginWallMs(0);
        QCOMPARE(f.lines(o).at(1), QStringLiteral(",IDLE"));
    }

    void separatorAndDecimal()
    {
        Fixture f;
        CsvExportOptions o = f.options();

        o.separator = QLatin1Char(',');
        o.decimal = QLatin1Char('.');

        QStringList lines = f.lines(o);

        QCOMPARE(lines.at(0), QStringLiteral("\"time, s\",T/G/MODE,\"T/G/ADC, mV\",T/G/MSG"));
        QCOMPARE(lines.at(4), QStringLiteral("5.000000,RUN,10.5,a;b"));

        o.separator = QLatin1Char('\t');
        lines = f.lines(o);
        QCOMPARE(lines.at(0), QStringLiteral("time, s\tT/G/MODE\tT/G/ADC, mV\tT/G/MSG"));
        QCOMPARE(lines.at(4), QStringLiteral("5.000000\tRUN\t10.5\ta;b"));

        /* Разделитель, совпадающий с десятичным знаком, и чужие знаки - ошибка. */
        CsvExportResult r;

        o.separator = QLatin1Char('.');
        f.lines(o, &r);
        QVERIFY(!r.ok);
        QVERIFY(!r.error.isEmpty());

        o.separator = QLatin1Char('|');
        f.lines(o, &r);
        QVERIFY(!r.ok);

        o.separator = QLatin1Char(';');
        o.decimal = QLatin1Char(';');
        f.lines(o, &r);
        QVERIFY(!r.ok);
    }

    void byteOrderMark()
    {
        Fixture f;
        CsvExportOptions o = f.options({QStringLiteral("MODE")});
        QBuffer buffer;

        o.bom = true;
        buffer.open(QIODevice::WriteOnly);
        QVERIFY(exportCsv(f.registry, o, &buffer).ok);
        QVERIFY(buffer.data().startsWith("\xEF\xBB\xBFtime, s;"));

        o.bom = false;
        buffer.close();
        buffer.setData(QByteArray());
        buffer.open(QIODevice::WriteOnly);
        QVERIFY(exportCsv(f.registry, o, &buffer).ok);
        QVERIFY(buffer.data().startsWith("time, s;"));

        /* По умолчанию - с BOM. */
        QVERIFY(CsvExportOptions().bom);
    }

    /* Все виды значений: числа - числами без единицы, единица - в заголовке; перечисления и строки - текстом. */
    void valueKinds()
    {
        Fixture f;
        SignalDesc d;

        d.kind = ValueKind::Bool;
        d.bitWidth = 1;
        const int up = f.define(QStringLiteral("UP"), d);

        d = SignalDesc();
        d.kind = ValueKind::Float;
        d.bitWidth = 32;
        d.unit = QStringLiteral("C");
        const int temp = f.define(QStringLiteral("TEMP"), d);

        d = SignalDesc();
        d.kind = ValueKind::Unsigned;
        d.bitWidth = 8;
        d.format = NumberFormat::Hex;
        const int flags = f.define(QStringLiteral("FLAGS"), d);

        d = SignalDesc();
        d.kind = ValueKind::Unsigned;
        d.bitWidth = 64;
        const int big = f.define(QStringLiteral("BIG"), d);

        d = SignalDesc();
        d.kind = ValueKind::Signed;
        d.bitWidth = 32;
        d.unit = QStringLiteral("rpm");
        const int speed = f.define(QStringLiteral("SPEED"), d);

        auto dict = std::make_shared<EnumDict>();

        dict->names = {{0, QStringLiteral("OFF")}};

        const int state = f.registry.defineSignal(f.group, QStringLiteral("STATE"), ValueKind::Enum, 8, dict);

        f.sample(up, 2, 1);
        f.sample(temp, 2, encodeDouble(21.5));
        f.sample(flags, 2, 0x1F);
        f.sample(big, 2, -1);
        f.sample(speed, 2, -1200);
        f.sample(state, 2, 7); // кода нет в словаре

        CsvExportOptions o = f.options({QStringLiteral("UP"), QStringLiteral("TEMP"), QStringLiteral("FLAGS"),
                                        QStringLiteral("BIG"), QStringLiteral("SPEED"), QStringLiteral("STATE"),
                                        QStringLiteral("MSG")});

        o.from = us(3.5);
        o.to = us(3.5);

        QCOMPARE(f.lines(o), QStringList({
                                 QStringLiteral("time, s;T/G/UP;T/G/TEMP, C;T/G/FLAGS;T/G/BIG;T/G/SPEED, rpm;T/G/STATE;T/G/MSG"),
                                 QStringLiteral("3,500000;1;21,5;0x1F;18446744073709551615;-1200;?7;\"a;b\""),
                             }));
    }

    void rawColumn()
    {
        Fixture f;
        CsvExportOptions o = f.options();

        o.raw = true;
        o.from = us(5.5);
        o.to = us(5.5);

        QCOMPARE(f.lines(o), QStringList({
                                 QStringLiteral("time, s;T/G/MODE;T/G/MODE, raw;T/G/ADC, mV;T/G/ADC, raw;T/G/MSG;T/G/MSG, raw"),
                                 QStringLiteral("5,500000;RUN;1;10,5;21;\"a;b\";"),
                             }));

        /* Неизвестное значение - пусто и в сырой колонке. */
        o.from = o.to = us(9.5);
        QCOMPARE(f.lines(o).at(1), QStringLiteral("9,500000;;;;;;"));

        o.form = CsvForm::Long;
        o.from = -CsvExportOptions::kUnbounded;
        o.to = us(2);
        QCOMPARE(f.lines(o), QStringList({QStringLiteral("time, s;signal;value;unit;raw"),
                                          QStringLiteral("2,000000;T/G/MODE;IDLE;;0"),
                                          QStringLiteral("2,000000;T/G/ADC;5;mV;10")}));
    }

    /* Несколько смен одного сигнала в один момент (записи одного сообщения по времени ПК): в широкой - последняя. */
    void sameMomentChanges()
    {
        Fixture f;
        SignalDesc d;

        d.kind = ValueKind::Unsigned;
        d.bitWidth = 16;

        const int cnt = f.define(QStringLiteral("CNT"), d);

        f.sample(cnt, 2, 1);
        f.sample(cnt, 2, 2);
        f.sample(cnt, 2, 3);

        CsvExportOptions o = f.options({QStringLiteral("CNT")});

        QCOMPARE(f.lines(o), QStringList({QStringLiteral("time, s;T/G/CNT"), QStringLiteral("2,000000;3")}));

        o.form = CsvForm::Long;
        QCOMPARE(f.lines(o).size(), 4);
        QCOMPARE(f.lines(o).last(), QStringLiteral("2,000000;T/G/CNT;3;"));
    }

    void negativeTime()
    {
        Fixture f;
        CsvExportOptions o = f.options({QStringLiteral("MODE")});

        o.from = -1500;
        QCOMPARE(f.lines(o).at(1), QStringLiteral("-0,001500;"));
    }

    void badOptions()
    {
        Fixture f;
        CsvExportResult r;
        CsvExportOptions o = f.options({QStringLiteral("NOPE")});

        f.lines(o, &r);
        QVERIFY(!r.ok && r.error.contains(QStringLiteral("T/G/NOPE")));

        o.signalPaths.clear();
        f.lines(o, &r);
        QVERIFY(!r.ok && !r.error.isEmpty());

        o = f.options();
        o.from = us(5);
        o.to = us(4);
        f.lines(o, &r);
        QVERIFY(!r.ok && !r.error.isEmpty());

        /* Повтор сигнала - одна колонка. */
        o = f.options({QStringLiteral("MODE"), QStringLiteral("MODE")});
        QCOMPARE(f.lines(o).first(), QStringLiteral("time, s;T/G/MODE"));
    }

    /* Отмена через progress: в файл ничего не попадает, прежний файл не тронут. */
    void cancelLeavesNothing()
    {
        Fixture f;
        SignalDesc d;

        d.kind = ValueKind::Unsigned;
        d.bitWidth = 32;

        const int cnt = f.define(QStringLiteral("CNT"), d);

        for (int i = 0; i < 100000; i++) {
            f.registry.signal(cnt).series.append(kSec + i * 50, kSec + i * 50, i, f.gen0);
        }

        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        const QString path = dir.filePath(QStringLiteral("out.csv"));

        for (const CsvForm form : {CsvForm::Wide, CsvForm::Long}) {
            CsvExportOptions o = f.options({QStringLiteral("CNT"), QStringLiteral("MODE")});
            qint64 calls = 0;
            qint64 lastDone = -1;
            qint64 total = 0;

            o.form = form;

            /* Без отмены: ход растёт до конца. */
            CsvExportResult r = exportCsvFile(f.registry, o, path, [&](const qint64 done, const qint64 all) {
                calls++;
                lastDone = done;
                total = all;

                return true;
            });

            QVERIFY2(r.ok, qPrintable(r.error));
            QVERIFY(calls >= 2);
            QCOMPARE(total, qint64(100004));
            QCOMPARE(lastDone, total);
            QVERIFY(QFile::exists(path));
            QVERIFY(QFile::remove(path));

            r = exportCsvFile(f.registry, o, path, [](qint64, qint64) { return false; });
            QVERIFY(!r.ok);
            QVERIFY(r.cancelled);
            QVERIFY(!QFile::exists(path));
            QVERIFY(QDir(dir.path()).entryList(QDir::Files).isEmpty());

            /* Прежний файл с этим именем остаётся как был. */
            {
                QFile old(path);

                QVERIFY(old.open(QIODevice::WriteOnly));
                old.write("old");
            }

            r = exportCsvFile(f.registry, o, path, [](qint64, qint64) { return false; });
            QVERIFY(r.cancelled);

            QFile old(path);

            QVERIFY(old.open(QIODevice::ReadOnly));
            QCOMPARE(old.readAll(), QByteArray("old"));
            old.close();
            QVERIFY(QFile::remove(path));
        }
    }

    void fileErrors()
    {
        Fixture f;
        QTemporaryDir dir;

        /* Каталога нет: ошибка с текстом, файла нет. */
        const QString path = dir.filePath(QStringLiteral("no/such/dir/out.csv"));
        const CsvExportResult r = exportCsvFile(f.registry, f.options(), path);

        QVERIFY(!r.ok && !r.cancelled);
        QVERIFY(!r.error.isEmpty());
        QVERIFY(!QFile::exists(path));

        /* Устройство не открыто на запись. */
        QBuffer closed;

        QVERIFY(!exportCsv(f.registry, f.options(), &closed).ok);
    }
};

QTEST_GUILESS_MAIN(TestCsvExport)

#include "tst_csvexport.moc"
