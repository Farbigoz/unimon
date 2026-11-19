#pragma once

/*
 * Файлы захвата для тестов открытия нескольких файлов: заданное начало записи
 * (по монотонным часам и по календарю) и поток одного устройства с известным
 * временем каждой датаграммы.
 */

#include "testschema.h"

#include "unimon/io/recorder.h"

#include <QFile>
#include <QtEndian>

namespace testcapture {

using um::Datagram;
using um::TimeUs;

constexpr TimeUs kSec = 1000000;
constexpr TimeUs kStep = 100000; // период данных устройства
constexpr qint64 kWall = 1795000000000; // начало первого файла по календарю, мс от 1970 (ноябрь 2026)

const QString kState = QStringLiteral("3A/CH/STATE");
const QString kAdc = QStringLiteral("3A/CH/ADC");
const QString kDevice = QStringLiteral("3A");

/*
 * Пишет файл захвата: начало записи startMono по монотонным часам и startWallMs
 * по календарю. Календарь Recorder берёт текущий, поэтому он правится в заголовке
 * (в обоих форматах он на одном месте).
 */
inline bool writeCapture(const QString &path, const TimeUs startMono, const qint64 startWallMs,
                         const QVector<Datagram> &batch, const um::RecordCodec codec = um::RecordCodec::Zlib)
{
    um::Recorder recorder;

    recorder.setCodec(codec);
    recorder.start(path, startMono);

    if (!recorder.isRecording()) {
        return false;
    }

    recorder.write(batch);
    recorder.stop();

    QFile file(path);
    char raw[8];

    qToLittleEndian<qint64>(startWallMs, raw);

    return file.open(QIODevice::ReadWrite) && file.seek(8) && file.write(raw, 8) == 8;
}

/* Файл прежнего формата UMREC1: заголовок и записи подряд, как писал Recorder до UMREC2. */
inline bool writeCaptureV1(const QString &path, const TimeUs startMono, const qint64 startWallMs,
                           const QVector<Datagram> &batch)
{
    QByteArray out("UMREC1\r\n", 8);
    char raw[8];

    const auto put = [&](const auto value) {
        qToLittleEndian(value, raw);
        out.append(raw, static_cast<int>(sizeof(value)));
    };

    put(qint64(startWallMs));
    put(qint64(startMono));

    for (const Datagram &d : batch) {
        const QByteArray source = d.source.toUtf8();

        put(quint32(8 + 4 + 2 + 2 + 2 + source.size() + d.payload.size()));
        put(qint64(d.pcUs));
        put(quint32(d.srcIp));
        put(quint16(d.srcPort));
        put(quint16(d.dstPort));
        put(quint16(source.size()));
        out.append(source);
        out.append(d.payload);
    }

    QFile file(path);

    return file.open(QIODevice::WriteOnly) && file.write(out) == out.size();
}

/*
 * Устройство 3 из testschema: каждые kStep шлёт запись CH; ADC - номер отсчёта
 * по порядку с начала потока, STATE - номер по модулю 3. Время устройства идёт
 * вровень со временем ПК.
 */
struct Stream {
    uint16_t seq = 0;
    int counter = 0;

    /*
     * Схема на моменте pc со временем устройства dev. known - так, как её ставит в
     * начало файла запись: копия, номера сообщений устройства она не занимает.
     */
    QVector<Datagram> schema(const TimeUs pc, const TimeUs dev, const bool known = false)
    {
        const uint16_t first = seq;
        QVector<Datagram> out;

        for (const testschema::Bytes &m : testschema::schemaMessages(3, seq, static_cast<uint64_t>(dev))) {
            out.append(testschema::datagram(m, pc));

            if (known) {
                out.last().source = um::knownSchemaSource();
            }
        }

        if (known) {
            seq = first;
        }

        return out;
    }

    /* Данные на [fromPc, toPc); время устройства в fromPc - dev. */
    QVector<Datagram> data(const TimeUs fromPc, const TimeUs toPc, const TimeUs dev)
    {
        QVector<Datagram> out;

        for (TimeUs pc = fromPc; pc < toPc; pc += kStep) {
            out.append(testschema::datagram(testschema::channelMessage(3, seq++, static_cast<uint64_t>(dev + pc - fromPc),
                                                                       static_cast<uint64_t>(counter % 3), 1, counter),
                                            pc));
            counter++;
        }

        return out;
    }
};

} // namespace testcapture
