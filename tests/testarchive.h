#pragma once

/*
 * Архив из нескольких частей для тестов индекса и чтения по участкам: три
 * устройства на 250 с, части двух процессов с промежутком, оборванная последняя
 * часть; подробно - archiveStream и archivePlan.
 */

#include "testcapture.h"

#include "unimon/core/ingest.h"
#include "unimon/core/registry.h"
#include "unimon/io/partindex.h"

#include <QDir>

#include <algorithm>

namespace testarchive {

using namespace um;
using testschema::Bytes;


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

inline constexpr TimeUs kSec = 1000000;
inline constexpr TimeUs kMs = 1000;
inline constexpr quint32 kIp3 = 0xC0A80002;
inline constexpr quint32 kIp7 = 0xC0A80007;

/* Сообщения схемы; часть i со временем устройства timeUs(i) - каждая часть отправлена в своё время. */
template <class Time>
inline std::vector<Bytes> schemaMessages(const udiag::schema_t &schema, const uint16_t source, uint16_t &seq, Time timeUs)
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

inline Bytes channel2(const uint16_t source, const uint16_t seq, const uint64_t timeUs, const int k)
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
inline QVector<Message> archiveStream()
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
inline QVector<PartPlan> archivePlan()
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
inline QVector<Datagram> knownSchemas(const PartPlan &part)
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

/*
 * Пишет части архива в dir; пути - по порядку. Последняя часть обрывается посреди
 * последнего блока. lateUs - сообщения 7A ложатся в файл на столько позже своего
 * времени приёма (как пачка другого источника, пришедшая с опозданием): соседние
 * блоки перекрываются по времени. v1Part - номер части, которая пишется в
 * прежнем формате UMREC1 (без блоков, индекс не строится).
 */
inline QStringList writeArchive(const QDir &dir, const TimeUs lateUs = 0, const int v1Part = -1)
{
    const QVector<Message> stream = archiveStream();
    const QVector<PartPlan> plan = archivePlan();
    QStringList paths;

    for (int n = 0; n < plan.size(); n++) {
        const PartPlan &part = plan[n];

        QVector<Datagram> batch = knownSchemas(part);
        QVector<QPair<TimeUs, Datagram>> data;

        for (const Message &m : stream) {
            if (m.t >= part.from && m.t < part.to) {
                Datagram d = testschema::datagram(m.bytes, part.startMono + (m.t - part.from));

                d.srcIp = m.ip;
                data.append({d.pcUs + (m.ip == kIp7 ? lateUs : 0), d});
            }
        }

        std::stable_sort(data.begin(), data.end(),
                         [](const QPair<TimeUs, Datagram> &a, const QPair<TimeUs, Datagram> &b) { return a.first < b.first; });

        for (const auto &item : qAsConst(data)) {
            batch.append(item.second);
        }

        const QString path = dir.filePath(part.name);

        if (n == v1Part) {
            if (!testcapture::writeCaptureV1(path, part.startMono, part.startWall, batch)) {
                return QStringList();
            }
        } else if (!testcapture::writeCapture(path, part.startMono, part.startWall, batch)) {
            return QStringList();
        }

        if (part.crashed && n != v1Part) {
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

inline PartIndexOptions testOptions()
{
    PartIndexOptions o;

    o.checkpointUs = kSec;
    o.bucketUs = 5 * kSec;
    o.liveQuietMs = 0;

    return o;
}

inline qint64 floorDiv(const qint64 a, const qint64 b)
{
    return (a >= 0) ? a / b : -((-a + b - 1) / b);
}


} // namespace testarchive
