#pragma once

/*
 * Приём сообщений udiag из последовательных портов (COM, UART через переходник).
 *
 * По порту идут кадры байтового потока: COBS(сообщение + CRC-16), затем 0x00, см.
 * proto/README.md. Источник выделяет из потока сообщения и отдаёт их наружу теми
 * же датаграммами, что сокет UDP и захват HSR: запись в файл и разбор о порте
 * ничего не знают. Вместо адреса отправителя у такой датаграммы условный адрес
 * порта (serialAddress), чтобы устройства с одним номером источника на разных
 * портах не слились в одно.
 *
 * Порт открывается только на чтение: в устройство программа ничего не передаёт.
 * Формат байта - 8 бит, без чётности, один стоп-бит. Живёт в потоке ввода-вывода.
 */

#include "unimon/core/datagram.h"
#include "unimon/io/hsrsource.h"

#include <QHash>
#include <QObject>

#include <functional>
#include <memory>

class QIODevice;
class QTimer;

namespace um {

class SerialSource : public QObject
{
    Q_OBJECT

public:
    /*
     * Чем открывать порт. Возвращает открытое на чтение устройство или nullptr и
     * текст ошибки. По умолчанию - QSerialPort; тесты подставляют своё устройство,
     * потому что настоящих портов на машине может не быть. Зовётся в потоке
     * источника; устройство источник забирает себе и сам удаляет.
     */
    using Opener = std::function<QIODevice *(const QString &port, int baud, QString *error)>;

    explicit SerialSource(QObject *parent = nullptr);
    ~SerialSource() override;

    /* Только до первого openPort(). */
    void setOpener(Opener opener);

    /*
     * Порты системы: id - имя порта ("COM3", "ttyUSB0"), description - имя для
     * человека ("COM3 - USB Serial Port (FTDI)"). Отсортированы по номеру порта.
     * Можно звать из любого потока.
     */
    static QVector<NetAdapter> listPorts(QString *error = nullptr);

    bool isOpen(const QString &port) const;

    /* Как часто сообщается счёт порта; по умолчанию 1000 мс. Только до первого openPort(). */
    void setStatsIntervalMs(int ms);

public slots:
    /*
     * Открытый порт с другой скоростью переоткрывается. Отказ сообщается через
     * portStateChanged(port, false, ошибка).
     */
    void openPort(const QString &port, int baud);
    void closePort(const QString &port);
    void closeAll();

signals:
    void datagrams(const QVector<um::Datagram> &batch);

    /*
     * error пуст, если всё в порядке. open == false с непустым error - порт не
     * открылся или закрылся сам (выдернули переходник): источник его уже закрыл.
     */
    void portStateChanged(const QString &port, bool open, const QString &error);

    /*
     * Счёт порта с момента открытия: принято байт, выделено сообщений с верной
     * суммой, отброшено кадров (неверная сумма, нарушение COBS). Сообщается с
     * шагом setStatsIntervalMs(), только если счёт изменился. Байты без сообщений
     * - признак неверной скорости или того, что на порту не udiag.
     */
    void portStats(const QString &port, quint64 bytes, quint64 messages, quint64 badFrames);

private:
    struct Port;

    void readPort(const QString &port);
    void failPort(const QString &port, const QString &error);
    void reportStats();
    void reportPort(const QString &port, Port *state);
    void destroyPort(Port *port);

    QHash<QString, Port *> m_ports;
    Opener m_opener;
    QTimer *m_statsTimer = nullptr;
    int m_statsIntervalMs = 1000;
};

} // namespace um
