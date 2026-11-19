/*
 * Индекс части захвата (partindex): контрольные точки, сводка, сцепление частей
 * архива, годность индекса, фоновое построение.
 *
 * Главная проверка - равенство разбору с начала: архив из нескольких частей
 * (перезапуски обоими способами, смена схемы с переменой вида сигнала, сборка
 * схемы и придержанные сообщения на стыке частей, строки, перечисления, числа с
 * плавающей точкой, потери и повторы, промежуток между частями, части разных
 * процессов, стык частей посреди пачки, оборванная последняя часть). Для каждой
 * контрольной точки каждой части: состояние точки плюс разбор до конца архива
 * дают тот же реестр и конвейер, что разбор всего архива с начала, - все
 * отсчёты после точки, часы и эпохи устройств, счётчики.
 */

#include "testcapture.h"

#include "unimon/core/ingest.h"
#include "unimon/core/registry.h"
#include "unimon/engine/monitor.h"
#include "unimon/io/archivefolder.h"
#include "unimon/io/archivewriter.h"
#include "unimon/io/partindex.h"

#include <QDir>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <map>

using namespace um;
using testschema::Bytes;

namespace {

/* Устройство 5A после перепрошивки: ADC стал числом с плавающей точкой (сигнал меняет вид), добавлено поле MODE. */
enum Field2 : uint16_t {
    G_STATE,
    G_UP,
    G_ADC,
    G_MODE,
};

inline constexpr udiag::field_desc_t FIELDS2[] = {
    udiag::field_enum("STATE", 0, 8, testschema::E_STATE),
    udiag::field_bit("UP", 9),
    udiag::field_float("ADC", 16),
    udiag::field_uint("MODE", 48, 8).with_unit("mode"),
};

inline constexpr uint16_t CH2_FIELDS[] = {G_STATE, G_UP, G_ADC, G_MODE};
inline constexpr udiag::record_desc_t RECORDS2[] = {udiag::make_record("CH", 7, CH2_FIELDS)};

UDIAG_SCHEMA(SCHEMA2, testschema::ENUMS, FIELDS2, RECORDS2);

constexpr TimeUs kSec = 1000000;
constexpr TimeUs kMs = 1000;
constexpr quint32 kIp3 = 0xC0A80002;
constexpr quint32 kIp7 = 0xC0A80007;

/* Сообщения схемы; часть i со временем устройства timeUs(i) - каждая часть отправлена в своё время. */
template <class Time>
std::vector<Bytes> schemaMessages(const udiag::schema_t &schema, const uint16_t source, uint16_t &seq, Time timeUs)
{
    const QByteArray name = testschema::deviceName(source).toUtf8();
    const size_t parts = udiag::schema_parts(schema, name.constData(), 64);
    std::vector<Bytes> out;

    for (size_t part = 0; part < parts; part++) {
        Bytes message(64);

        message.resize(udiag::build_schema_message(message.data(), 64, schema,
                                                   {source, seq++, static_cast<uint64_t>(timeUs(static_cast<int>(part)))},
                                                   name.constData(), part));
        out.push_back(std::move(message));
    }

    return out;
}

Bytes channel2(const uint16_t source, const uint16_t seq, const uint64_t timeUs, const int k)
{
    uint8_t buffer[udiag::UDP_MAX_MESSAGE] = {};
    udiag::data_writer w(SCHEMA2, buffer, sizeof(buffer), {source, seq, timeUs});

    w.begin(0);
    w.set(G_STATE, static_cast<uint64_t>(k % 3));
    w.set(G_UP, static_cast<uint64_t>(k % 2));
    w.set_float(G_ADC, 0.5f * static_cast<float>(k));
    w.set(G_MODE, static_cast<uint64_t>((k / 10) % 4));
    w.end();

    return Bytes(buffer, buffer + w.size());
}

/* Сообщение по времени архива: t - мкс от начала первой части. */
struct Message {
    TimeUs t = 0;
    Bytes bytes;
    quint32 ip = kIp3;
};

/* Часть архива: окно времени архива, начало по монотонным часам записавшего процесса и по календарю. */
struct PartPlan {
    QString name;
    TimeUs from = 0;
    TimeUs to = 0;
    TimeUs startMono = 0;
    qint64 startWall = 0;
    bool crashed = false;
};

/*
 * Поток трёх устройств на 250 с:
 *   3A - CH раз в 100 мс (перечисление, бит, целое), ENV раз в секунду со своим
 *        временем (float, масштаб, hex, строка), LOG раз в 3,7 с (перечисление со
 *        значениями, строка до конца записи), LOGIC дважды за всё время (редкий
 *        сигнал); потери (пропуск номера) и повторы; пачка из 100 сообщений по 2 мс
 *        вокруг стыка первой и второй частей;
 *   5A - CH раз в 250 мс; перезапуск со временем назад на 25 с; молчание 40..57 с,
 *        после которого время устройства идёт вперёд, но не сходится с часами ПК
 *        (перезапуск подтверждается следующим пакетом, на 59 с); на 170 с перепрошивка: данные
 *        по новой схеме приходят раньше неё и ждут, схема собирается по частям;
 *   7A - другой адрес: данные с 57 с приходят раньше схемы, схема собирается
 *        частями по 0,4 с с 59,2 с - сборка и придержанные сообщения на стыке частей.
 */
QVector<Message> archiveStream()
{
    QVector<Message> out;
    const auto add = [&out](const TimeUs t, const Bytes &bytes, const quint32 ip = kIp3) { out.append({t, bytes, ip}); };
    const auto live = [](const TimeUs t) { return t < 118 * kSec || t >= 150 * kSec; };

    /* 3A */
    {
        uint16_t seq = 0;
        int k = 0;
        const auto dev = [](const TimeUs t) { return static_cast<uint64_t>(kSec + t); };

        for (const Bytes &m : testschema::schemaMessages(3, seq, dev(200 * kMs))) {
            add(200 * kMs, m);
        }

        QVector<TimeUs> times;

        for (TimeUs t = 500 * kMs; t < 250 * kSec; t += 100 * kMs) {
            if (t >= 59900 * kMs && t < 60100 * kMs) {
                continue;
            }

            times.append(t);
        }

        for (TimeUs t = 59900 * kMs; t < 60100 * kMs; t += 2 * kMs) {
            times.append(t);
        }

        std::sort(times.begin(), times.end());

        for (const TimeUs t : times) {
            if (!live(t)) {
                k++;
                continue;
            }

            if (k % 50 == 49) {
                seq++; // потеря
            }

            const Bytes m = testschema::channelMessage(3, seq++, dev(t), static_cast<uint64_t>((k / 7) % 3),
                                                       static_cast<uint64_t>((k / 13) % 2), k % 50 - 25);

            add(t, m);

            if (k % 37 == 0) {
                add(t + 300, m); // повтор
            }

            k++;
        }

        int e = 0;

        for (TimeUs t = 1 * kSec + 50 * kMs; t < 250 * kSec; t += kSec, e++) {
            if (!live(t)) {
                continue;
            }

            testschema::DataMessage m(3, seq++, dev(t));
            const QByteArray serial = QStringLiteral("S%1").arg((e / 10) % 100, 2, 10, QLatin1Char('0')).toLatin1();

            m.w.begin(testschema::R_ENV, dev(t) - 5000);
            m.w.set_float(testschema::F_TEMP, 20.5f + static_cast<float>(e % 7) * 0.25f);
            m.w.set(testschema::F_VOLT, static_cast<uint64_t>(3300 + e % 5));
            m.w.set(testschema::F_FLAGS, static_cast<uint64_t>(e & 0xFF));
            m.w.set_string(testschema::F_SERIAL, serial.constData());
            m.w.end();
            add(t, m.bytes());
        }

        static constexpr int kLevels[] = {10, 20, -1};
        int l = 0;

        for (TimeUs t = 2 * kSec + 30 * kMs; t < 250 * kSec; t += 3700 * kMs, l++) {
            if (!live(t)) {
                continue;
            }

            testschema::DataMessage m(3, seq++, dev(t));
            const QByteArray text = QStringLiteral("event %1").arg(l % 25).toUtf8();

            m.w.begin(testschema::R_LOG);
            m.w.set_int(testschema::F_LEVEL, kLevels[l % 3]);
            m.w.set_string(testschema::F_TEXT, text.constData());
            m.w.end();
            add(t, m.bytes());
        }

        for (const auto &logic : {qMakePair(1 * kSec + 70 * kMs, 2), qMakePair(170 * kSec + 70 * kMs, 1)}) {
            testschema::DataMessage m(3, seq++, dev(logic.first));

            m.w.begin(testschema::R_LOGIC);
            m.w.set(testschema::F_FSM, static_cast<uint64_t>(logic.second));
            m.w.set(testschema::F_COUNTER, 777);
            m.w.end();
            add(logic.first, m.bytes());
        }
    }

    /* 5A */
    {
        uint16_t seq = 0;
        int k = 0;

        /* Время устройства: от включения; включения - в -5 с, 24,9 с, 41 с и 169,9 с времени архива. */
        const auto dev = [](const TimeUs t) {
            const TimeUs boot = (t >= 170 * kSec) ? 169900 * kMs
                                                  : (t >= 57 * kSec) ? 41 * kSec : (t >= 25 * kSec) ? 24900 * kMs : -5 * kSec;

            return static_cast<uint64_t>(t - boot);
        };

        for (const Bytes &m : testschema::schemaMessages(5, seq, dev(300 * kMs))) {
            add(300 * kMs, m);
        }

        for (TimeUs t = 500 * kMs; t < 250 * kSec; t += 250 * kMs, k++) {
            /* После 57 с - пауза в 2 с: подозрение перезапуска держится и попадает в контрольные точки. */
            if (!live(t) || (t > 40 * kSec && t < 57 * kSec) || (t > 57 * kSec && t < 59 * kSec)) {
                continue;
            }

            if (t == 25 * kSec || t == 57 * kSec || t == 170 * kSec) {
                seq = 0; // перезапуск: номера сначала
            }

            if (t >= 170 * kSec) {
                add(t, channel2(5, seq++, dev(t), k));
            } else {
                add(t, testschema::channelMessage(5, seq++, dev(t), static_cast<uint64_t>(k % 3), 1, k));
            }
        }

        uint16_t schemaSeq = 900;
        const auto at = [](const int part) { return 172500 * kMs + part * 400 * kMs; };
        int part = 0;

        for (const Bytes &m : schemaMessages(SCHEMA2, 5, schemaSeq, [&](const int i) { return dev(at(i)); })) {
            add(at(part++), m);
        }
    }

    /* 7A */
    {
        uint16_t seq = 0;
        int k = 0;
        const auto dev = [](const TimeUs t) { return static_cast<uint64_t>(3 * kSec + t); };

        for (TimeUs t = 57 * kSec; t < 118 * kSec; t += 200 * kMs, k++) {
            add(t, testschema::channelMessage(7, seq++, dev(t), static_cast<uint64_t>(k % 3), 0, -k), kIp7);
        }

        uint16_t schemaSeq = 500;
        const auto at = [](const int part) { return 59200 * kMs + part * 400 * kMs; };
        int part = 0;

        for (const Bytes &m : schemaMessages(testschema::SCHEMA, 7, schemaSeq, [&](const int i) { return dev(at(i)); })) {
            add(at(part++), m, kIp7);
        }
    }

    std::stable_sort(out.begin(), out.end(), [](const Message &a, const Message &b) { return a.t < b.t; });

    return out;
}

/* Части: первые две - один процесс, после промежутка 32 с - две части другого процесса, последняя оборвана. */
QVector<PartPlan> archivePlan()
{
    const TimeUs mono1 = 1000 * kSec;
    const TimeUs mono3 = 7000 * kSec;
    const qint64 wall = testcapture::kWall;

    return {
        {QStringLiteral("arch_2026-11-19_10-00-00.umrec"), 0, 60 * kSec, mono1, wall, false},
        {QStringLiteral("arch_2026-11-19_10-01-00.umrec"), 60 * kSec, 118 * kSec, mono1 + 60 * kSec, wall + 60000, false},
        {QStringLiteral("arch_2026-11-19_10-02-30.umrec"), 150 * kSec, 210 * kSec, mono3, wall + 150000, false},
        {QStringLiteral("arch_2026-11-19_10-03-30.umrec"), 210 * kSec, 250 * kSec, mono3 + 60 * kSec, wall + 210000, true},
    };
}

/* Схемы, которые запись ставит в начало части: всё, что собрано к её началу. */
QVector<Datagram> knownSchemas(const PartPlan &part)
{
    QVector<Datagram> out;
    uint16_t seq = 0;

    const auto add = [&](const std::vector<Bytes> &messages, const quint32 ip) {
        for (const Bytes &m : messages) {
            Datagram d = testschema::datagram(m, part.startMono);

            d.source = knownSchemaSource();
            d.srcIp = ip;
            out.append(d);
        }
    };

    if (part.from > 0) {
        add(testschema::schemaMessages(3, seq, 0), kIp3);
        add(part.from >= 175 * kSec ? schemaMessages(SCHEMA2, 5, seq, [](int) { return 0; })
                                    : testschema::schemaMessages(5, seq, 0),
            kIp3);
    }

    if (part.from >= 62 * kSec) {
        add(testschema::schemaMessages(7, seq, 0), kIp7);
    }

    return out;
}

/* Пишет части архива в dir; пути - по порядку. Последняя часть обрывается посреди последнего блока. */
QStringList writeArchive(const QDir &dir)
{
    const QVector<Message> stream = archiveStream();
    QStringList paths;

    for (const PartPlan &part : archivePlan()) {
        QVector<Datagram> batch = knownSchemas(part);

        for (const Message &m : stream) {
            if (m.t >= part.from && m.t < part.to) {
                Datagram d = testschema::datagram(m.bytes, part.startMono + (m.t - part.from));

                d.srcIp = m.ip;
                batch.append(d);
            }
        }

        const QString path = dir.filePath(part.name);

        if (!testcapture::writeCapture(path, part.startMono, part.startWall, batch)) {
            return QStringList();
        }

        if (part.crashed) {
            qint64 cut = 0;

            {
                RecordReader reader;

                if (!reader.open(path) || reader.blocks().isEmpty()) {
                    return QStringList();
                }

                cut = reader.blocks().last().end() - 10;
            }

            QFile file(path);

            if (!file.open(QIODevice::ReadWrite) || !file.resize(cut)) {
                return QStringList();
            }
        }

        paths.append(path);
    }

    return paths;
}

PartIndexOptions testOptions()
{
    PartIndexOptions o;

    o.checkpointUs = kSec;
    o.bucketUs = 5 * kSec;
    o.liveQuietMs = 0;

    return o;
}

qint64 floorDiv(const qint64 a, const qint64 b)
{
    return (a >= 0) ? a / b : -((-a + b - 1) / b);
}

QString str(const qint64 v)
{
    return QString::number(v);
}

/* Первое различие реестров; full - разбор с начала, got - с контрольной точки. Пусто - равны. */
QString diffRegistry(const Registry &full, const Registry &got)
{
    if (full.deviceCount() != got.deviceCount() || full.groupCount() != got.groupCount()
        || full.signalCount() != got.signalCount()) {
        return QStringLiteral("число объектов: %1/%2/%3 и %4/%5/%6")
            .arg(full.deviceCount())
            .arg(full.groupCount())
            .arg(full.signalCount())
            .arg(got.deviceCount())
            .arg(got.groupCount())
            .arg(got.signalCount());
    }

    for (int i = 0; i < full.deviceCount(); i++) {
        const DeviceInfo &a = full.device(i);
        const DeviceInfo &b = got.device(i);

        if (a.name != b.name || a.origin != b.origin || a.groupIds != b.groupIds) {
            return QStringLiteral("устройство %1: имя, источник или группы").arg(a.name);
        }

        if (a.stats != b.stats) {
            return QStringLiteral("устройство %1: счётчики (пакеты %2/%3, потери %4/%5, повторы %6/%7)")
                .arg(a.name, str(a.stats.packets), str(b.stats.packets), str(a.stats.lostPackets),
                     str(b.stats.lostPackets), str(a.stats.duplicates), str(b.stats.duplicates));
        }

        if (a.clock.saveState() != b.clock.saveState()) {
            const DeviceClock::State x = a.clock.saveState();
            const DeviceClock::State y = b.clock.saveState();

            return QStringLiteral("устройство %1: состояние часов (поколение %2/%3, эпоха %4/%5, слежение %6/%7, "
                                  "окно %8/%9 мин %10/%11, сегментов %12/%13, подозрение %14/%15)")
                .arg(a.name, str(x.generation), str(y.generation), str(x.nextEpoch), str(y.nextEpoch), str(x.track),
                     str(y.track), str(x.windowStart), str(y.windowStart))
                .arg(str(x.windowMin), str(y.windowMin), str(x.segments.size()), str(y.segments.size()),
                     str(x.suspect), str(y.suspect));
        }

        const QVector<ClockSegment> &sa = a.clock.segments();
        const QVector<ClockSegment> &sb = b.clock.segments();

        if (sb.size() > sa.size() || sa.mid(sa.size() - sb.size()) != sb || a.clock.restarts() != b.clock.restarts()) {
            return QStringLiteral("устройство %1: сегменты %2 и %3").arg(a.name).arg(sa.size()).arg(sb.size());
        }
    }

    for (int i = 0; i < full.groupCount(); i++) {
        const GroupInfo &a = full.group(i);
        const GroupInfo &b = got.group(i);

        if (a.path != b.path || a.device != b.device || a.records != b.records || a.signalIds != b.signalIds) {
            return QStringLiteral("группа %1: записи %2 и %3").arg(a.path, str(a.records), str(b.records));
        }
    }

    for (int i = 0; i < full.signalCount(); i++) {
        const SignalInfo &a = full.signal(i);
        const SignalInfo &b = got.signal(i);

        if (a.path != b.path || a.kind != b.kind || a.bitWidth != b.bitWidth || a.unit != b.unit
            || a.scale != b.scale || a.offset != b.offset || a.format != b.format || bool(a.dict) != bool(b.dict)
            || (a.dict && a.dict->names != b.dict->names)) {
            return QStringLiteral("сигнал %1: описание").arg(a.path);
        }

        if (bool(a.texts) != bool(b.texts) || (a.texts && a.texts->size() != b.texts->size())) {
            return QStringLiteral("сигнал %1: таблица строк").arg(a.path);
        }

        for (int k = 0; a.texts && k < a.texts->size(); k++) {
            if (a.texts->at(k) != b.texts->at(k)) {
                return QStringLiteral("сигнал %1: строка %2").arg(a.path).arg(k);
            }
        }

        if (a.series.tail() != b.series.tail()) {
            return QStringLiteral("сигнал %1: хвост истории (принято %2/%3, сохранено %4/%5)")
                .arg(a.path, str(a.series.received()), str(b.series.received()), str(a.series.stored()),
                     str(b.series.stored()));
        }

        const int n = b.series.size();
        const int base = a.series.size() - n;

        if (base < 0) {
            return QStringLiteral("сигнал %1: отсчётов больше, чем с начала").arg(a.path);
        }

        for (int k = 0; k < n; k++) {
            if (a.series.pcAt(base + k) != b.series.pcAt(k) || a.series.devAt(base + k) != b.series.devAt(k)
                || a.series.valueAt(base + k) != b.series.valueAt(k)) {
                return QStringLiteral("сигнал %1: отсчёт %2 из %3").arg(a.path).arg(k).arg(n);
            }
        }
    }

    return QString();
}

QString diffIngest(const Ingest::State &a, const Ingest::State &b)
{
    const Ingest::Totals &ta = a.totals;
    const Ingest::Totals &tb = b.totals;

    if (ta.datagrams != tb.datagrams || ta.binary != tb.binary || ta.unknown != tb.unknown || ta.bad != tb.bad
        || ta.held != tb.held || ta.noSchema != tb.noSchema || ta.badSchema != tb.badSchema) {
        return QStringLiteral("счётчики конвейера: датаграмм %1/%2").arg(str(ta.datagrams), str(tb.datagrams));
    }

    if (a.streams.size() != b.streams.size() || a.nameOwners != b.nameOwners) {
        return QStringLiteral("потоки или владельцы имён");
    }

    for (int i = 0; i < a.streams.size(); i++) {
        const Ingest::State::Stream &x = a.streams[i];
        const Ingest::State::Stream &y = b.streams[i];
        const QString name = QString::number(x.key, 16);

        if (x.key != y.key || x.device != y.device || x.hasSchema != y.hasSchema || x.schema.body != y.schema.body
            || x.schema.hash != y.schema.hash || x.name != y.name || !(x.assembler == y.assembler)) {
            return QStringLiteral("поток %1: схема или сборка схемы").arg(name);
        }

        if (x.undecoded != y.undecoded || x.haveLast != y.haveLast || x.lastSeq != y.lastSeq || x.recent != y.recent) {
            return QStringLiteral("поток %1: номера и повторы").arg(name);
        }

        if (x.records.size() != y.records.size()) {
            return QStringLiteral("поток %1: записи").arg(name);
        }

        for (int r = 0; r < x.records.size(); r++) {
            if (x.records[r].id != y.records[r].id || x.records[r].group != y.records[r].group
                || x.records[r].fields.size() != y.records[r].fields.size()) {
                return QStringLiteral("поток %1: запись %2").arg(name).arg(r);
            }

            for (int f = 0; f < x.records[r].fields.size(); f++) {
                if (x.records[r].fields[f].field != y.records[r].fields[f].field
                    || x.records[r].fields[f].signal != y.records[r].fields[f].signal) {
                    return QStringLiteral("поток %1: поле записи %2").arg(name).arg(r);
                }
            }
        }

        if (x.held.size() != y.held.size()) {
            return QStringLiteral("поток %1: придержано %2 и %3").arg(name).arg(x.held.size()).arg(y.held.size());
        }

        for (int h = 0; h < x.held.size(); h++) {
            const Ingest::State::Held &p = x.held[h];
            const Ingest::State::Held &q = y.held[h];

            if (p.payload != q.payload || p.pc != q.pc || p.clocked != q.clocked || p.stamp.dev != q.stamp.dev
                || p.stamp.generation != q.stamp.generation || p.stamp.restarted != q.stamp.restarted) {
                return QStringLiteral("поток %1: придержанное %2").arg(name).arg(h);
            }
        }
    }

    return QString();
}

/* Что попало в состояние контрольной точки: чтобы проверка точно задела трудные места. */
struct Coverage {
    int checkpoints = 0;
    int suspect = 0;    // подозревается перезапуск
    int held = 0;       // придержанные сообщения
    int assembling = 0; // начатая сборка схемы
    int texts = 0;      // строки в таблицах
};

void noteCoverage(const Registry &registry, const Ingest &ingest, Coverage *c)
{
    c->checkpoints++;

    for (int i = 0; i < registry.deviceCount(); i++) {
        c->suspect += registry.device(i).clock.saveState().suspect ? 1 : 0;
    }

    for (const Ingest::State::Stream &s : ingest.saveState().streams) {
        c->held += s.held.isEmpty() ? 0 : 1;
        c->assembling += s.assembler.chunks.empty() ? 0 : 1;
    }

    for (int i = 0; i < registry.signalCount(); i++) {
        c->texts += (registry.signal(i).texts && registry.signal(i).texts->size() > 0) ? 1 : 0;
    }
}

/* Разбор архива с начала тем же путём, что открытие нескольких файлов. */
bool decodeAll(const QVector<CapturePart> &parts, Registry *registry, Ingest *ingest)
{
    return loadCaptureParts(parts, registry, ingest);
}

int deviceIndex(const PartIndex &index, const QString &name)
{
    for (int i = 0; i < index.deviceCount(); i++) {
        if (index.deviceName(i) == name) {
            return i;
        }
    }

    return -1;
}

} // namespace

class TestPartIndex : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { registerDatagramTypes(); }

    /* Состояние каждой контрольной точки плюс разбор до конца - то же, что разбор всего архива с начала. */
    void checkpointsReproduceFullDecode()
    {
        QTemporaryDir dir;
        const QStringList paths = writeArchive(QDir(dir.path()));
        QVector<CapturePart> parts;
        QString error;

        QVERIFY(!paths.isEmpty());
        QVERIFY2(planCaptureFiles(paths, &parts, &error), qPrintable(error));
        QCOMPARE(parts.size(), 4);
        QVERIFY(parts[3].damaged);

        Registry full;
        Ingest fullIngest(&full);

        QVERIFY(decodeAll(parts, &full, &fullIngest));

        const Ingest::State fullState = fullIngest.saveState();
        IndexReport report;

        QVERIFY2(ensurePartIndexes(parts, testOptions(), IndexProgress(), &report, &error), qPrintable(error));
        QCOMPARE(report.built, 4);
        QVERIFY2(report.problems.isEmpty(), qPrintable(report.problems.join("; ")));

        const TimeUs base = parts.first().startMonoUs;
        Coverage coverage;

        for (int k = 0; k < parts.size(); k++) {
            PartIndex index;

            QVERIFY2(index.load(PartIndex::pathFor(parts[k].path), &error), qPrintable(error));
            QCOMPARE(index.hasPredecessor(), k > 0);
            QCOMPARE(index.damaged(), k == 3);
            QVERIFY(index.checkpoints().size() >= 30);
            QCOMPARE(index.checkpoints().first().block, 0);
            QCOMPARE(index.checkpoints().first().timeUs, TimeUs(0));

            for (int c = 0; c < index.checkpoints().size(); c++) {
                Registry registry;
                Ingest ingest(&registry);

                QVERIFY2(index.restore(c, &registry, &ingest, parts[k].offsetUs, &error), qPrintable(error));
                noteCoverage(registry, ingest, &coverage);
                ingest.setOrigin(base);

                int next = -1;

                QVERIFY(feedPartBlocks(parts[k], base, index.checkpoints()[c].block, &ingest, std::numeric_limits<TimeUs>::max(), &next));
                QCOMPARE(next, index.decodedBlocks());

                for (int j = k + 1; j < parts.size(); j++) {
                    QVERIFY(feedPartBlocks(parts[j], base, 0, &ingest));
                }

                const QString where = QStringLiteral("часть %1, точка %2 (%3 с): ")
                                          .arg(k + 1)
                                          .arg(c)
                                          .arg(static_cast<double>(index.checkpoints()[c].timeUs) / kSec);
                const QString diff = diffRegistry(full, registry);

                QVERIFY2(diff.isEmpty(), qPrintable(where + diff));

                const QString ingestDiff = diffIngest(fullState, ingest.saveState());

                QVERIFY2(ingestDiff.isEmpty(), qPrintable(where + ingestDiff));
            }
        }

        /* Проверка задела трудные места: подозрение на перезапуск, придержанное, сборку схемы, строки. */
        QVERIFY(coverage.checkpoints > 150);
        QVERIFY2(coverage.suspect >= 2, "точки не попали на подозрение перезапуска");
        QVERIFY2(coverage.held > 0, "ни одна точка не попала на придержанные сообщения");
        QVERIFY2(coverage.assembling > 0, "ни одна точка не попала на сборку схемы");
        QVERIFY(coverage.texts > 0);

        /* Конец части и начало следующей - одно состояние (на общей оси). */
        for (int k = 0; k + 1 < parts.size(); k++) {
            PartIndex a;
            PartIndex b;
            Registry ra;
            Registry rb;
            Ingest ia(&ra);
            Ingest ib(&rb);

            QVERIFY(a.load(PartIndex::pathFor(parts[k].path)));
            QVERIFY(b.load(PartIndex::pathFor(parts[k + 1].path)));
            QVERIFY(a.restore(a.checkpoints().size() - 1, &ra, &ia, parts[k].offsetUs));
            QVERIFY(b.restore(0, &rb, &ib, parts[k + 1].offsetUs));
            QCOMPARE(b.predecessor(), a.part());
            QCOMPARE(b.predecessorContentCrc(), a.contentCrc());
            QCOMPARE(b.predecessorDeltaUs(), parts[k + 1].offsetUs - parts[k].offsetUs);

            const QString diff = diffRegistry(ra, rb);

            QVERIFY2(diff.isEmpty(), qPrintable(diff));
            QVERIFY2(diffIngest(ia.saveState(), ib.saveState()).isEmpty(), qPrintable(QString::number(k)));
        }
    }

    /* Редкий сигнал известен с начала части благодаря предыдущей части; часть, открытая отдельно, его не знает. */
    void valuesKnownAtPartStartFromPredecessor()
    {
        QTemporaryDir dir;
        const QStringList paths = writeArchive(QDir(dir.path()));
        QVector<CapturePart> parts;
        QString error;
        const QString fsm = QStringLiteral("3A/LOGIC/FSM");

        QVERIFY(!paths.isEmpty());
        QVERIFY2(planCaptureFiles(paths, &parts, &error), qPrintable(error));
        QVERIFY2(ensurePartIndexes(parts, testOptions(), IndexProgress(), nullptr, &error), qPrintable(error));

        /* Третья часть сама по себе: FSM в ней приходит только на 20-й секунде. */
        Registry alone;
        Ingest aloneIngest(&alone);

        QVERIFY(loadCaptureFile(parts[2].path, &alone, &aloneIngest));
        QCOMPARE(alone.signal(alone.findSignal(fsm)).series.pcAt(0), 20 * kSec + 70 * kMs);

        for (int k = 1; k < parts.size(); k++) {
            PartIndex index;
            Registry registry;
            Ingest ingest(&registry);

            QVERIFY(index.load(PartIndex::pathFor(parts[k].path)));
            QVERIFY(index.restore(0, &registry, &ingest));

            const int id = registry.findSignal(fsm);

            QVERIFY(id >= 0);
            QVERIFY2(!registry.signal(id).series.isEmpty(), qPrintable(QString::number(k)));
            QCOMPARE(registry.signal(id).series.lastValue(), qint64(k == 3 ? 1 : 2));

            /* Сводка: известно с первого интервала. */
            const QVector<SignalBucket> buckets = index.signalBuckets(index.findSignal(fsm), 0, 5 * kSec);

            QVERIFY(!buckets.isEmpty());
            QVERIFY(buckets.first().known);
            QCOMPARE(buckets.first().last, qint64(k == 3 ? 1 : 2));
        }

        /* Без предыдущей части часть начинается с нуля. */
        const QString single = dir.filePath(QStringLiteral("alone.umidx"));

        QVERIFY2(buildPartIndex(parts[2].path, nullptr, 0, testOptions(), single, IndexProgress(), &error),
                 qPrintable(error));

        PartIndex index;
        Registry registry;
        Ingest ingest(&registry);

        QVERIFY(index.load(single));
        QVERIFY(!index.hasPredecessor());
        QVERIFY(index.restore(0, &registry, &ingest));
        QCOMPARE(registry.signalCount(), 0);
    }

    /* Сводка совпадает с подсчётом по разбору всего архива. */
    void summariesMatchBruteForce()
    {
        QTemporaryDir dir;
        const QStringList paths = writeArchive(QDir(dir.path()));
        QVector<CapturePart> parts;
        QString error;
        const PartIndexOptions options = testOptions();

        QVERIFY(!paths.isEmpty());
        QVERIFY2(planCaptureFiles(paths, &parts, &error), qPrintable(error));
        QVERIFY2(ensurePartIndexes(parts, options, IndexProgress(), nullptr, &error), qPrintable(error));

        /* Разбор с начала по частям: что добавила каждая часть. */
        Registry full;
        Ingest ingest(&full);
        const TimeUs base = parts.first().startMonoUs;

        full.reset();
        ingest.reset(false);
        ingest.setOrigin(base);

        for (int k = 0; k < parts.size(); k++) {
            QHash<QString, quint64> storedBefore;
            QHash<QString, DeviceStats> statsBefore;

            for (int i = 0; i < full.signalCount(); i++) {
                storedBefore.insert(full.signal(i).path, full.signal(i).series.stored());
            }

            for (int i = 0; i < full.deviceCount(); i++) {
                statsBefore.insert(full.device(i).name, full.device(i).stats);
            }

            QVERIFY(feedPartBlocks(parts[k], base, 0, &ingest));

            PartIndex index;

            QVERIFY(index.load(PartIndex::pathFor(parts[k].path)));
            QCOMPARE(index.signalCount(), full.signalCount());

            for (int i = 0; i < full.signalCount(); i++) {
                const SignalInfo &s = full.signal(i);

                /* Смена вида стёрла историю ADC у 5A посреди третьей части: тут подсчёт по истории невозможен. */
                if (k == 2 && s.path == QStringLiteral("5A/CH/ADC")) {
                    continue;
                }

                const int id = index.findSignal(s.path);

                QCOMPARE(id, i);
                QCOMPARE(index.signalKind(id), s.kind);

                const quint64 fresh = s.series.stored() - storedBefore.value(s.path, 0);
                const int first = s.series.size() - static_cast<int>(fresh);
                std::map<qint64, SignalBucket> expected;

                for (int n = first; n < s.series.size(); n++) {
                    const qint64 b = floorDiv(s.series.pcAt(n) - parts[k].offsetUs, options.bucketUs);
                    SignalBucket &e = expected[b];
                    const qint64 v = s.series.valueAt(n);

                    e.min = (e.changes == 0) ? v : qMin(e.min, v);
                    e.max = (e.changes == 0) ? v : qMax(e.max, v);
                    e.last = v;
                    e.changes++;
                }

                bool known = first > 0;
                qint64 last = known ? s.series.valueAt(first - 1) : 0;

                for (const SignalBucket &got : index.signalBuckets(id)) {
                    const auto it = expected.find(got.bucket);
                    const QString where = QStringLiteral("%1, часть %2, интервал %3").arg(s.path).arg(k + 1).arg(got.bucket);

                    if (it == expected.end()) {
                        QVERIFY2(got.changes == 0, qPrintable(where));
                    } else {
                        known = true;
                        last = it->second.last;
                        QVERIFY2(got.changes == it->second.changes, qPrintable(where));
                        QVERIFY2(got.hasRange == (s.kind != ValueKind::Text), qPrintable(where));

                        if (got.hasRange) {
                            QVERIFY2(got.min == it->second.min && got.max == it->second.max, qPrintable(where));
                        }

                        expected.erase(it);
                    }

                    QVERIFY2(got.known == known && (!known || got.last == last), qPrintable(where));
                }

                QVERIFY2(expected.empty(), qPrintable(s.path));
            }

            for (int d = 0; d < full.deviceCount(); d++) {
                const DeviceInfo &device = full.device(d);
                const DeviceStats before = statsBefore.value(device.name);
                DeviceBucket sum;

                for (const DeviceBucket &b : index.deviceBuckets(d)) {
                    sum.packets += b.packets;
                    sum.lostPackets += b.lostPackets;
                    sum.duplicates += b.duplicates;
                    sum.undecoded += b.undecoded;
                }

                QCOMPARE(sum.packets, device.stats.packets - before.packets);
                QCOMPARE(sum.lostPackets, device.stats.lostPackets - before.lostPackets);
                QCOMPARE(sum.duplicates, device.stats.duplicates - before.duplicates);
                QCOMPARE(sum.undecoded, device.stats.undecoded - before.undecoded);
            }
        }

        /* Перезапуски 5A: в первой части - назад во времени (25 с) и по расхождению часов (57 с), в третьей - перепрошивка. */
        PartIndex first;
        PartIndex third;

        QVERIFY(first.load(PartIndex::pathFor(parts[0].path)));
        QVERIFY(third.load(PartIndex::pathFor(parts[2].path)));
        QCOMPARE(first.deviceRestarts(deviceIndex(first, QStringLiteral("5A"))), (QVector<TimeUs>{25 * kSec, 57 * kSec}));
        QCOMPARE(third.deviceRestarts(deviceIndex(third, QStringLiteral("5A"))), (QVector<TimeUs>{20 * kSec}));
        QVERIFY(first.deviceRestarts(deviceIndex(first, QStringLiteral("3A"))).isEmpty());

        /* Приём: у 5A в первой части - разрыв на молчание. */
        const QVector<ClockSegment> segments = first.deviceSegments(deviceIndex(first, QStringLiteral("5A")));

        QVERIFY(segments.size() >= 3);
        QCOMPARE(segments.last().endPc, 59750 * kMs);

        /* Строка из сводки читается по таблице индекса. */
        const int text = first.findSignal(QStringLiteral("3A/LOG/TEXT"));
        const QVector<SignalBucket> textBuckets = first.signalBuckets(text, 0, 10 * kSec);

        QVERIFY(textBuckets.first().known);
        QVERIFY(first.text(text, textBuckets.first().last).startsWith(QStringLiteral("event ")));
    }

    /* Изменённая часть, испорченный индекс, другие настройки - индекс строится заново, цепочка - сколько нужно. */
    void staleOrCorruptIndexRebuilt()
    {
        QTemporaryDir dir;
        const QStringList paths = writeArchive(QDir(dir.path()));
        QVector<CapturePart> parts;
        IndexReport report;
        QString error;

        QVERIFY(!paths.isEmpty());
        QVERIFY2(planCaptureFiles(paths, &parts, &error), qPrintable(error));
        QVERIFY2(ensurePartIndexes(parts, testOptions(), IndexProgress(), &report, &error), qPrintable(error));
        QCOMPARE(report.built, 4);

        report = IndexReport();
        QVERIFY(ensurePartIndexes(parts, testOptions(), IndexProgress(), &report, &error));
        QCOMPARE(report.valid, 4);
        QCOMPARE(report.built, 0);

        /* Вторая часть изменилась (мусор в конце): её индекс негоден, у третьей - другое начальное состояние по опознанию. */
        {
            QFile file(parts[1].path);

            QVERIFY(file.open(QIODevice::Append));
            QVERIFY(file.write("x", 1) == 1);
        }

        report = IndexReport();
        QVERIFY2(ensurePartIndexes(parts, testOptions(), IndexProgress(), &report, &error), qPrintable(error));
        QCOMPARE(report.built, 2);
        QCOMPARE(report.valid, 2); // четвёртая: содержимое третьей то же

        PartIndex second;

        QVERIFY(second.load(PartIndex::pathFor(parts[1].path)));
        QVERIFY(!second.part().closed);
        QVERIFY(second.damaged());

        /* Испорченный индекс первой части не читается и строится заново; вторая годна - содержимое первой то же. */
        {
            QFile file(PartIndex::pathFor(parts[0].path));

            QVERIFY(file.open(QIODevice::ReadWrite));

            const qint64 size = file.size();

            QVERIFY(file.seek(size / 2));

            char c = 0;

            QVERIFY(file.getChar(&c));
            QVERIFY(file.seek(size / 2));
            QVERIFY(file.putChar(static_cast<char>(c ^ 0x5A)));
        }

        PartIndex broken;

        QVERIFY(!broken.load(PartIndex::pathFor(parts[0].path), &error));
        report = IndexReport();
        QVERIFY2(ensurePartIndexes(parts, testOptions(), IndexProgress(), &report, &error), qPrintable(error));
        QCOMPARE(report.built, 1);
        QCOMPARE(report.valid, 3);

        /* Другие настройки - все заново. */
        PartIndexOptions other = testOptions();

        other.bucketUs = 10 * kSec;
        report = IndexReport();
        QVERIFY(ensurePartIndexes(parts, other, IndexProgress(), &report, &error));
        QCOMPARE(report.built, 4);

        /* Отмена: прервано, уже построенные индексы остаются годными. */
        other.bucketUs = 20 * kSec;

        int calls = 0;

        report = IndexReport();
        QVERIFY(!ensurePartIndexes(parts, other, [&calls](qint64, qint64) { return ++calls < 80; }, &report, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(report.built >= 1 && report.built < 4);
    }

    /* Оборванная (без оглавления) часть: пока она недавно менялась - считается пишущейся, потом индексируется. */
    void crashedPartIndexedWhenQuiet()
    {
        QTemporaryDir dir;
        const QStringList paths = writeArchive(QDir(dir.path()));
        QVector<CapturePart> parts;
        IndexReport report;
        QString error;
        PartIndexOptions options = testOptions();

        QVERIFY(!paths.isEmpty());
        QVERIFY2(planCaptureFiles(paths, &parts, &error), qPrintable(error));

        options.liveQuietMs = 3600 * 1000;
        QVERIFY(ensurePartIndexes(parts, options, IndexProgress(), &report, &error));
        QCOMPARE(report.built, 3);
        QCOMPARE(report.skipped, 1);
        QVERIFY(report.problems.first().contains(QStringLiteral("пишется")));
        QVERIFY(!QFileInfo::exists(PartIndex::pathFor(parts[3].path)));

        /* Тот же файл, переставший меняться: индексируется и продолжает третью часть. */
        report = IndexReport();
        QVERIFY(ensurePartIndexes(parts, testOptions(), IndexProgress(), &report, &error));
        QCOMPARE(report.built, 1);
        QCOMPARE(report.valid, 3);

        PartIndex index;

        QVERIFY(index.load(PartIndex::pathFor(parts[3].path)));
        QVERIFY(!index.part().closed);
        QVERIFY(index.hasPredecessor());

        RecordReader reader;

        QVERIFY(reader.open(parts[3].path));
        QVERIFY(reader.tailDamaged());
        QCOMPARE(index.decodedBlocks(), reader.blocks().size());
    }

    /* Одна часть по имени: предыдущие части той же папки и приставки индексируются раньше, от самой ранней. */
    void ensurePartIndexWalksBackThroughArchive()
    {
        QTemporaryDir dir;
        const QStringList paths = writeArchive(QDir(dir.path()));
        IndexReport report;
        QString error;

        QVERIFY(!paths.isEmpty());
        QCOMPARE(archivePredecessor(paths[2]), paths[1]);
        QVERIFY(archivePredecessor(paths[0]).isEmpty());

        /* Чужой файл в папке в цепочку не входит. */
        QVERIFY(QFile::copy(paths[1], dir.filePath(QStringLiteral("other_2026-11-19_10-01-30.umrec"))));

        QVERIFY2(ensurePartIndex(paths[3], QString(), testOptions(), IndexProgress(), &report, &error), qPrintable(error));
        QCOMPARE(report.built, 4);

        for (int k = 1; k < paths.size(); k++) {
            PartIndex index;

            QVERIFY(index.load(PartIndex::pathFor(paths[k]), nullptr, true));
            QVERIFY(index.hasPredecessor());
            QCOMPARE(index.predecessor().fileName, QFileInfo(paths[k - 1]).fileName());
        }

        /* Всё уже годно: только проверка. */
        report = IndexReport();
        QVERIFY(ensurePartIndex(paths[3], QString(), testOptions(), IndexProgress(), &report, &error));
        QCOMPARE(report.built, 0);
        QCOMPARE(report.valid, 2); // сама часть и ближайшая с годным индексом
    }

    /* Запись в папку: закрытые части индексируются в фоне, следующая продолжает предыдущую; кольцо уносит индекс. */
    void folderPartsIndexedInBackgroundAndRingRemovesIndex()
    {
        QTemporaryDir dir;
        ArchiveWriter writer;
        ArchiveFolder folder(&writer);
        ArchiveFolderOptions options;
        QSignalSpy indexed(&folder, &ArchiveFolder::partIndexed);
        QString error;
        testcapture::Stream stream;

        folder.setPollIntervalMs(0);
        folder.setFreeSpaceQuery([](const QString &) { return 1000 * kGiB; });
        folder.setIndexing(true, false);

        options.folder = dir.path();
        options.prefix = QStringLiteral("bg");
        options.partSeconds = 0;
        options.maxPartBytes = 3000;

        QVERIFY2(folder.start(options, monoNowUs(), &error), qPrintable(error));

        /* Время приёма - "сейчас": части идут одна за другой без перекрытия, как при настоящей записи. */
        const TimeUs start = monoNowUs();

        folder.write(stream.schema(start, kSec));

        for (int i = 0; i < 200; i++) {
            const TimeUs pc = monoNowUs();

            folder.write(stream.data(pc, pc + 1, kSec + pc - start));
        }

        const QStringList parts = folder.parts();

        folder.close();
        QVERIFY(parts.size() >= 3);
        QTRY_COMPARE_WITH_TIMEOUT(indexed.count(), parts.size(), 30000);
        QVERIFY(PartIndexer::instance()->waitIdle(30000));

        for (const QList<QVariant> &call : qAsConst(indexed)) {
            QVERIFY2(call[1].toBool(), qPrintable(call[2].toString()));
        }

        for (int k = 0; k < parts.size(); k++) {
            PartIndex index;

            QVERIFY2(index.load(PartIndex::pathFor(parts[k]), &error), qPrintable(error));
            QCOMPARE(index.hasPredecessor(), k > 0);

            if (k > 0) {
                QCOMPARE(index.predecessor().fileName, QFileInfo(parts[k - 1]).fileName());
            }
        }

        /* Кольцо на одну часть: старые части уходят вместе с индексами. */
        QSignalSpy deleted(&folder, &ArchiveFolder::partDeleted);

        options.limit = ArchiveLimit::Ring;
        options.ringMaxBytes = 1;
        QVERIFY2(folder.start(options, monoNowUs(), &error), qPrintable(error));
        QCOMPARE(deleted.count(), parts.size());

        /* Новая часть может получить имя удалённой (та же секунда): проверяются индексы и список удалённых. */
        for (int k = 0; k < parts.size(); k++) {
            QCOMPARE(deleted[k][0].toString(), parts[k]);
            QVERIFY(!QFileInfo::exists(PartIndex::pathFor(parts[k])));
        }

        folder.close();
        QVERIFY(PartIndexer::instance()->waitIdle(30000));
    }

    /* Monitor: закрытые файлы архива индексируются в фоне, сигнал - archivePartIndexed; второй файл продолжает первый. */
    void monitorIndexesArchiveFiles()
    {
        QTemporaryDir dir;
        const QString first = dir.filePath(QStringLiteral("run_a.umrec"));
        const QString second = dir.filePath(QStringLiteral("run_b.umrec"));
        Monitor monitor;
        QSignalSpy indexed(&monitor, &Monitor::archivePartIndexed);
        QString error;
        uint16_t seq = 0;

        const auto send = [&monitor](const Bytes &m) {
            monitor.feed(QByteArray(reinterpret_cast<const char *>(m.data()), static_cast<int>(m.size())), kIp3);
        };

        QVERIFY2(monitor.startArchive(first, &error), qPrintable(error));

        for (const Bytes &m : testschema::schemaMessages(3, seq, 1000)) {
            send(m);
        }

        send(testschema::channelMessage(3, seq++, 2000, 1, 1, 10));

        /* FSM приходит только в первый файл. */
        {
            testschema::DataMessage m(3, seq++, 3000);

            m.w.begin(testschema::R_LOGIC);
            m.w.set(testschema::F_FSM, 2);
            m.w.end();
            send(m.bytes());
        }

        QTRY_VERIFY(monitor.value(QStringLiteral("3A/LOGIC/FSM")).valid);
        QVERIFY2(monitor.startArchive(second, &error), qPrintable(error));
        send(testschema::channelMessage(3, seq++, 4000, 2, 0, 20));
        QTRY_COMPARE(monitor.value(QStringLiteral("3A/CH/STATE")).raw, qint64(2));
        monitor.stopArchive();

        QTRY_COMPARE_WITH_TIMEOUT(indexed.count(), 2, 30000);
        QCOMPARE(indexed[0][0].toString(), first);
        QCOMPARE(indexed[1][0].toString(), second);
        QVERIFY2(indexed[1][1].toBool(), qPrintable(indexed[1][2].toString()));

        PartIndex index;
        Registry registry;
        Ingest ingest(&registry);

        QVERIFY2(index.load(PartIndex::pathFor(second), &error), qPrintable(error));
        QVERIFY(index.hasPredecessor());
        QCOMPARE(index.predecessor().fileName, QStringLiteral("run_a.umrec"));

        /* Начало второго файла знает FSM из первого. */
        QVERIFY(index.restore(0, &registry, &ingest));
        QCOMPARE(registry.signal(registry.findSignal(QStringLiteral("3A/LOGIC/FSM"))).series.lastValue(), qint64(2));
        QVERIFY(PartIndexer::instance()->waitIdle(30000));
    }
};

QTEST_MAIN(TestPartIndex)
#include "tst_partindex.moc"
