#pragma once

#include "unimon/core/timebase.h"

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QVector>

namespace um {

/* Нагрузка одной датаграммы UDP, как её отдал источник (сокет или захват HSR). */
struct Datagram {
    TimeUs pcUs = 0;   // время приёма по монотонным часам ПК
    QString source;    // какой источник принял, например "udp:12345"
    quint32 srcIp = 0; // a.b.c.d -> a << 24 | b << 16 | c << 8 | d; у порта - serialAddress()
    quint16 srcPort = 0;
    quint16 dstPort = 0;
    QByteArray payload;
};

using DatagramBatch = QVector<Datagram>;

/*
 * Имя источника у датаграммы, которую никто не принимал: это сообщение схемы,
 * известной программе до начала захвата. Такие датаграммы вписываются в начало
 * файла захвата, чтобы он разбирался и без рассылки схемы внутри себя. По ним
 * узнаётся только схема: во время, счётчики и потери они не идут.
 */
inline QString knownSchemaSource()
{
    return QStringLiteral("<schema>");
}

inline bool isKnownSchema(const Datagram &d)
{
    return d.source == knownSchemaSource();
}

/*
 * Сообщение из последовательного порта - та же датаграмма, только адреса
 * отправителя у неё нет. Имя источника у неё "com:<порт>", а на месте адреса
 * стоит условный адрес порта: по нему устройства с одним номером источника на
 * разных портах остаются разными устройствами. Старший байт условного адреса
 * нулевой - у настоящего отправителя такого адреса не бывает; остальное -
 * контрольная сумма имени порта, одна и та же от запуска к запуску.
 */
inline QString serialSourceLabel(const QString &port)
{
    return QStringLiteral("com:") + port;
}

inline quint32 serialAddress(const QString &port)
{
    quint32 hash = 2166136261u; // FNV-1a

    for (const QChar c : port) {
        hash = (hash ^ c.unicode()) * 16777619u;
    }

    hash = (hash ^ (hash >> 24)) & 0x00FFFFFFu;

    return hash ? hash : 1;
}

/* Имя порта, если датаграмма пришла из последовательного порта; иначе пусто. */
inline QString serialPortOf(const Datagram &d)
{
    static const QString prefix = QStringLiteral("com:");

    return ((d.srcIp >> 24) == 0 && d.source.startsWith(prefix)) ? d.source.mid(prefix.size()) : QString();
}

} // namespace um

Q_DECLARE_METATYPE(um::Datagram)

namespace um {

/* Нужно один раз до первого соединения сигналов между потоками. */
inline void registerDatagramTypes()
{
    qRegisterMetaType<um::Datagram>("um::Datagram");
    qRegisterMetaType<QVector<um::Datagram>>("QVector<um::Datagram>");
}

} // namespace um
