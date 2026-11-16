#pragma once

#include "core/timebase.h"

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QVector>

namespace um {

/* Нагрузка одной датаграммы UDP, как её отдал источник (сокет или захват HSR). */
struct Datagram {
    TimeUs pcUs = 0;   // время приёма по монотонным часам ПК
    QString source;    // какой источник принял, например "udp:12345"
    quint32 srcIp = 0; // a.b.c.d -> a << 24 | b << 16 | c << 8 | d
    quint16 srcPort = 0;
    quint16 dstPort = 0;
    QByteArray payload;
};

using DatagramBatch = QVector<Datagram>;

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
