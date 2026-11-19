#pragma once

/*
 * Источники приёма и запись сырого потока в одном потоке ввода-вывода. Общая
 * часть захвата unimon (Engine) и монитора для программы-хоста (Monitor).
 * Запись - ArchiveWriter (файл) под управлением ArchiveFolder (папка с частями,
 * сторож свободного места): файлы открываются и закрываются через archive().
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
 * внутри - напрямую с udp() и writer(), а с портами и картами - командами
 * вида openSerialNow, чтобы набор знал, какие из них нужны.
 *
 * Переподключение (setAutoReconnect): COM-порт или сетевая карта, отказавшие
 * сами (выдернули переходник), по желанию не закрываются, а ждут возвращения.
 * Набор помнит, с какими настройками источник открыт командой, и пробует открыть
 * его снова по таймеру в потоке ввода-вывода.
 */

#include "unimon/core/datagram.h"

#include <QHash>
#include <QObject>
#include <QThread>

#include <utility>

class QTimer;

namespace um {

class ArchiveFolder;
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
     * Переподключение пропавших источников; по умолчанию выключено. Касается
     * COM-портов и сетевых карт HSR: сокет UDP сам не пропадает. Можно менять на
     * ходу.
     *
     * Включено: порт или карта, отказавшие сами, не закрываются, а ждут
     * возвращения - вместо закрытия с ошибкой приходит sourceWaiting (один раз).
     * Набор пробует открыть их снова с теми же настройками (скорость, имя карты):
     * порты - раз в секунду (setReconnectIntervalMs), карты - вдвое реже, их
     * открытие через Npcap дороже. Неудачная попытка ничего не сообщает; удачная - обычное
     * sourceStateChanged(open). Закрытие командой (closeSerial, closeAdapter,
     * closeAll) отменяет ожидание и сообщается закрытием без ошибки. Источник,
     * не открывшийся по команде, не ждёт: это, как и раньше, закрытие с ошибкой.
     *
     * Выключено, когда источники уже ждут: они закрываются с той ошибкой, с
     * которой отказали.
     */
    void setAutoReconnect(bool on);
    bool autoReconnect() const { return m_autoReconnect; }

    /* Как часто пробовать открыть ждущий порт, мс; по умолчанию 1000. Карты - вдвое реже. */
    void setReconnectIntervalMs(int ms);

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
    ArchiveFolder *archive() const { return m_archive; }

    /*
     * Команды портам и картам в самом потоке ввода-вывода: звать только внутри
     * io(). Выполняются сразу: после вызова источник уже открыт или уже отказал
     * (это видно по hsr()->isOpen(), serial()->isOpen()). Открывать и закрывать
     * порты и карты нужно через них, а не напрямую через hsr() и serial(): иначе
     * набор не узнает, что источник нужен, и не переподключит его.
     */
    void openAdapterNow(const QString &id, const QString &description);
    void closeAdapterNow(const QString &id);
    void openSerialNow(const QString &port, int baud);
    void closeSerialNow(const QString &port);

    /* Все источники, вместе с сокетом UDP и ждущими переподключения. */
    void closeAllNow();

    /*
     * Порт или карта пропали из системы (их больше нет в списке), а сам источник
     * мог этого и не заметить. С переподключением источник ждёт возвращения, как
     * отказавший сам, с текстом error; без него - закрывается, как по команде.
     */
    void dropAdapterNow(const QString &id, const QString &error);
    void dropSerialNow(const QString &port, const QString &error);

    /* Источник ждёт переподключения. Внутри io(). */
    bool isWaiting(SourceKind kind, const QString &id) const;

signals:
    /*
     * Пачка принятых датаграмм. Испускается в потоке ввода-вывода, когда пачка
     * уже отдана записи; приёмник из другого потока получает её через очередь
     * своего потока.
     */
    void datagrams(const QVector<um::Datagram> &batch);

    /*
     * Источник открыт или закрыт; error пуст, если всё в порядке. Закрытие с
     * ошибкой - источник отказал сам или не открылся, и сам он не вернётся. Этот и
     * остальные сигналы состояния испускаются в потоке владельца набора.
     */
    void sourceStateChanged(um::SourceKind kind, const QString &id, bool open, const QString &error);

    /* То же по видам источников, с подробностями, см. UdpSource, HsrSource, SerialSource. */
    void udpStateChanged(bool listening, quint16 port, const QString &error);
    void adapterStateChanged(const QString &id, bool open, const QString &error);
    void serialStateChanged(const QString &port, bool open, const QString &error);

    /*
     * Источник отказал сам и ждёт переподключения - только при включённом
     * setAutoReconnect, вместо закрытия с ошибкой. Дальше придёт открытие, когда
     * источник вернётся, или закрытие без ошибки, если его закроют командой.
     */
    void sourceWaiting(um::SourceKind kind, const QString &id, const QString &error);

    /* То же по видам источников. */
    void adapterWaiting(const QString &id, const QString &error);
    void serialWaiting(const QString &port, const QString &error);

    /* Счёт COM-порта с открытия: байты, сообщения, отброшенные кадры. Раз в секунду, если изменился. */
    void serialStats(const QString &port, quint64 bytes, quint64 messages, quint64 badFrames);

private:
    /* Отправляет f в поток ввода-вывода, не дожидаясь. */
    template <class F>
    void post(F &&f);

    /* Поток ввода-вывода: пачка от любого источника или от feed. */
    void route(const QVector<um::Datagram> &batch);

    /*
     * Источник открыт командой: с чем открывать его снова и ждёт ли он
     * переподключения. Живёт в потоке ввода-вывода.
     */
    struct Wanted {
        int baud = 0;        // порт
        QString description; // карта
        bool waiting = false;
        QString error;       // с чем отказал
    };

    /* Поток ввода-вывода: что сообщили сами источники. */
    void onAdapterState(const QString &id, bool open, const QString &error);
    void onSerialState(const QString &port, bool open, const QString &error);

    /* Поток ввода-вывода: источник отказал сам или пропал - ждать или забыть. */
    void lose(SourceKind kind, const QString &id, const QString &error);
    void setAutoReconnectNow(bool on);
    void retryWaiting();
    void updateRetryTimer();

    QHash<QString, Wanted> &wanted(SourceKind kind) { return kind == SourceKind::Hsr ? m_wantedAdapters : m_wantedSerial; }

    /* Сообщения о состоянии уходят в поток владельца набора: там испускаются все сигналы состояния. */
    void reportState(SourceKind kind, const QString &id, bool open, const QString &error);
    void reportWaiting(SourceKind kind, const QString &id, const QString &error);

    QThread m_thread;
    QObject *m_relay; // опора в потоке ввода-вывода: через него идут пачки, команды и io()
    UdpSource *m_udp;
    HsrSource *m_hsr;
    SerialSource *m_serial;
    ArchiveWriter *m_writer;
    ArchiveFolder *m_archive;
    QTimer *m_retryTimer; // в потоке ввода-вывода

    bool m_autoReconnect = false; // в потоке владельца, для autoReconnect()

    /* Дальше - только в потоке ввода-вывода. */
    bool m_ioAutoReconnect = false;
    int m_retryTick = 0;
    bool m_command = false; // идёт команда: состояния источников сообщаются как есть, учёт - после неё
    bool m_quiet = false;   // идёт попытка переподключения или тихое закрытие: что сообщить, решает сам вызов
    QHash<QString, Wanted> m_wantedAdapters;
    QHash<QString, Wanted> m_wantedSerial;
};

} // namespace um

Q_DECLARE_METATYPE(um::SourceKind)
