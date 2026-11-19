#pragma once

/*
 * Источники приёма и запись сырого потока в одном потоке ввода-вывода. Общая
 * часть захвата unimon (Engine) и монитора для программы-хоста (Monitor).
 *
 * Сам набор живёт в потоке того, кто его создал. Источники (UDP, кольцо HSR,
 * COM-порты) и запись (ArchiveWriter) работают в своём потоке "unimon-io": там
 * датаграмма получает метку времени ПК, и занятость остальных потоков на время
 * не влияет. Каждая пачка датаграмм в этом потоке сначала уходит в запись, а
 * уже затем сигналом datagrams - разбору: в файл датаграмма попадает раньше,
 * чем куда-либо ещё.
 *
 * Команды источникам не ждут: результат приходит сигналами. Если в потоке
 * ввода-вывода нужно сделать несколько шагов разом (открыть источник и тут же,
 * не пропустив ни одной датаграммы, начать запись), это делается через io(), а
 * внутри - напрямую с udp(), hsr(), serial() и writer().
 */

#include "unimon/core/datagram.h"

#include <QObject>
#include <QThread>

#include <utility>

namespace um {

class ArchiveWriter;
class HsrSource;
class SerialSource;
class UdpSource;

enum class SourceKind {
    Udp,    // id - номер порта
    Hsr,    // id - сетевая карта (NetAdapter::id)
    Serial, // id - имя порта ("COM3")
};

class SourceSet : public QObject
{
    Q_OBJECT

public:
    explicit SourceSet(QObject *parent = nullptr);

    /* Источники закрываются, запись заканчивается; ждёт конца потока ввода-вывода. */
    ~SourceSet() override;

    /* ---- Источники. Вызовы не ждут: результат приходит сигналами состояния. ---- */

    /* Сокет UDP на всех адресах. Повторный вызов с другим портом переоткрывает сокет. */
    void openUdp(quint16 port);
    void closeUdp();

    /* Кольцо HSR через Npcap, только приём. Порт назначения UDP, который пропускается; 0 - любой. */
    void setHsrUdpPort(quint16 port);
    void openAdapter(const QString &id, const QString &description);
    void closeAdapter(const QString &id);

    /* COM-порт, только чтение, 8N1. Открытый порт с другой скоростью переоткрывается. */
    void openSerial(const QString &port, int baud);
    void closeSerial(const QString &port);

    void closeAll();

    /*
     * Датаграмма, принятая не источниками набора. Время приёма ставится в момент
     * вызова, дальше она идёт тем же путём: в запись, затем в datagrams. Можно
     * звать из любого потока.
     */
    void feed(const QByteArray &payload, quint32 srcIp, quint16 srcPort, quint16 dstPort, const QString &source);

    /*
     * Выполняет f в потоке ввода-вывода и дожидается конца. Из самого потока
     * ввода-вывода звать нельзя.
     */
    template <class F>
    void io(F &&f) const
    {
        QMetaObject::invokeMethod(m_relay, std::forward<F>(f), Qt::BlockingQueuedConnection);
    }

    /*
     * Источники и запись. Живут в потоке ввода-вывода: методы звать внутри io(),
     * сигналы можно подключать откуда угодно.
     */
    UdpSource *udp() const { return m_udp; }
    HsrSource *hsr() const { return m_hsr; }
    SerialSource *serial() const { return m_serial; }
    ArchiveWriter *writer() const { return m_writer; }

signals:
    /*
     * Пачка принятых датаграмм. Испускается в потоке ввода-вывода, когда пачка
     * уже отдана записи; приёмник из другого потока получает её через очередь
     * своего потока.
     */
    void datagrams(const QVector<um::Datagram> &batch);

    /* Источник открыт или закрыт; error пуст, если всё в порядке. Закрытие с ошибкой - источник отказал сам. */
    void sourceStateChanged(um::SourceKind kind, const QString &id, bool open, const QString &error);

    /* То же по видам источников, с подробностями, см. UdpSource, HsrSource, SerialSource. */
    void udpStateChanged(bool listening, quint16 port, const QString &error);
    void adapterStateChanged(const QString &id, bool open, const QString &error);
    void serialStateChanged(const QString &port, bool open, const QString &error);

    /* Счёт COM-порта с открытия: байты, сообщения, отброшенные кадры. Раз в секунду, если изменился. */
    void serialStats(const QString &port, quint64 bytes, quint64 messages, quint64 badFrames);

private:
    /* Отправляет f в поток ввода-вывода, не дожидаясь. */
    template <class F>
    void post(F &&f);

    /* Поток ввода-вывода: пачка от любого источника или от feed. */
    void route(const QVector<um::Datagram> &batch);

    QThread m_thread;
    QObject *m_relay; // опора в потоке ввода-вывода: через него идут пачки, команды и io()
    UdpSource *m_udp;
    HsrSource *m_hsr;
    SerialSource *m_serial;
    ArchiveWriter *m_writer;
};

} // namespace um

Q_DECLARE_METATYPE(um::SourceKind)
