#pragma once

/*
 * Живой приём для программы-хоста: источники, разбор udiag, текущее состояние
 * модулей и запись архива.
 *
 * Один Monitor на процесс. Создаётся в потоке интерфейса хоста; внутри у него
 * два своих потока: в потоке ввода-вывода работают источники и запись архива
 * (SourceSet), в потоке разбора - конвейер приёма и реестр сигналов. Поэтому
 * разбор не мешает отрисовке хоста, а занятость хоста не влияет на метки времени.
 *
 * Ось времени (TimeUs в Value, DeviceState, событиях) идёт от создания монитора;
 * её ноль по календарю - originWallMs().
 *
 * Архив пишется одним из двух способов. Файлами хоста: startArchive(path)
 * начинает файл, повторный вызов с другим путём закрывает текущий и начинает
 * следующий без потери данных. Или в папку с автоматической нарезкой и
 * пределами (startArchiveFolder, см. ArchiveFolder): части по времени и
 * размеру, кольцо по объёму и возрасту, остановка или удаление старых частей,
 * когда кончается место. stopArchive() прекращает запись. Файл (часть) -
 * захват unimon (.umrec): его открывают unimon, unimon_mcp и Player. В обоих
 * способах запись останавливается с ошибкой, когда на диске остаётся меньше
 * минимума свободного места.
 *
 * Подробное описание - docs/library.md.
 */

#include "unimon/core/datagram.h"
#include "unimon/engine/stateview.h"
#include "unimon/io/archivefolder.h"
#include "unimon/io/hsrsource.h"
#include "unimon/io/sourceset.h"

#include <QThread>

#include <functional>
#include <memory>

namespace um {

class AdapterWatcher;
class MonitorCore;
class SerialSource;

class Monitor : public StateView
{
    Q_OBJECT

public:
    explicit Monitor(QObject *parent = nullptr);
    ~Monitor() override;

    /* ---- Источники. Вызовы не ждут: результат приходит сигналом sourceStateChanged. ---- */

    /* Сокет UDP на всех адресах. Повторный вызов с другим портом переоткрывает сокет. */
    void openUdp(quint16 port);
    void closeUdp();

    /* Кольцо HSR через Npcap, только приём. Порт назначения UDP, который пропускается; 0 - любой. */
    void setHsrUdpPort(quint16 port);
    void openAdapter(const QString &id, const QString &description = QString());
    void closeAdapter(const QString &id);

    /* COM-порт, только чтение, 8N1. Открытый порт с другой скоростью переоткрывается. */
    void openSerial(const QString &port, int baud);
    void closeSerial(const QString &port);

    void closeAllSources();

    /*
     * Переподключать пропавшие COM-порты и сетевые карты HSR; по умолчанию
     * выключено, можно менять в любой момент. Включено: источник, отказавший сам
     * (выдернули переходник), не закрывается, а ждёт - вместо sourceStateChanged
     * с ошибкой приходит sourceWaiting. Библиотека открывает его снова с теми же
     * настройками, как только он вернётся (порт пробуется раз в секунду, карта -
     * раз в две), и сообщает sourceStateChanged(open). Закрытие командой отменяет
     * ожидание. Выключение закрывает ждущие источники с ошибкой, с которой они
     * отказали.
     */
    void setAutoReconnect(bool on);
    bool autoReconnect() const;

    /* Источник COM-портов: тесты подставляют ему своё устройство вместо порта (SerialSource::setOpener). */
    SerialSource *serialSource() const;

    /*
     * Датаграмма, принятая самим хостом (своим сокетом, своим транспортом).
     * Разбирается и пишется в архив так же, как от источников библиотеки. Время
     * приёма ставится в момент вызова. srcIp и source различают потоки устройств:
     * устройства с одним номером источника и разными srcIp - разные устройства.
     * Можно звать из любого потока.
     */
    void feed(const QByteArray &payload, quint32 srcIp = 0, quint16 srcPort = 0, quint16 dstPort = 0,
              const QString &source = QStringLiteral("host"));

    /* ---- Интерфейсы ---- */

    /* Сетевые карты для HSR (нужен Npcap) и COM-порты системы. Опрос может занимать время. */
    static QVector<NetAdapter> availableAdapters(QString *error = nullptr);
    static QVector<NetAdapter> availableSerialPorts(QString *error = nullptr);

    /*
     * Следить за списками карт и портов: при включении сразу приходят текущие
     * списки, дальше - при каждом изменении (вставили переходник). Опрос идёт в
     * отдельных потоках.
     */
    void watchInterfaces(bool on);

    /* ---- Архив ---- */

    /*
     * Закрывает текущий файл архива (если есть; запись в папку тоже прекращается)
     * и начинает новый. Пустой путь - то же, что stopArchive(). Ждёт открытия
     * файла. false и текст в error, если файл не открылся или на его диске меньше
     * минимума свободного места (setArchiveSpaceGuard): тогда архив не пишется.
     * Место проверяется и дальше, раз в несколько секунд: когда его меньше
     * минимума, запись останавливается - archiveStateChanged(false, файл, ошибка).
     */
    bool startArchive(const QString &path, QString *error = nullptr);

    /*
     * Архив в папку: части с именами <приставка>_ГГГГ-ММ-ДД_чч-мм-сс.umrec режутся
     * по границам периода местного времени и по размеру, свободное место и пределы
     * кольца проверяются сами (см. ArchiveFolderOptions, ArchiveFolder).
     * Закрывает текущий файл (если есть). Ждёт открытия первой части. false и
     * текст в error, если писать нельзя: папка не создаётся, места меньше минимума.
     */
    bool startArchiveFolder(const ArchiveFolderOptions &options, QString *error = nullptr);
    void stopArchive();

    bool isArchiving() const { return !m_archivePath.isEmpty() || !m_archiveFolder.isEmpty(); }

    /* Текущий файл архива; в папке - текущая часть. Пусто, если архив не пишется. */
    QString archiveFile() const { return m_archivePath; }

    /* Папка архива (абсолютный путь); пусто, если архив пишется не в папку или не пишется. */
    QString archiveFolder() const { return m_archiveFolder; }

    /* Части архива в папке по времени, вместе с текущей. Ждёт поток ввода-вывода. */
    QStringList archiveParts() const;

    /* Состояние записи: папка, текущая часть, число частей, объём, свободное место. Ждёт поток ввода-вывода. */
    ArchiveStatus archiveStatus() const;

    /* Сколько байт записано в текущий файл (часть); -1, если архив не пишется. Ждёт поток ввода-вывода. */
    qint64 archiveSize() const;

    /*
     * Пределы свободного места для startArchive: меньше warnFreeBytes -
     * archiveSpaceLow, меньше minFreeBytes - запись останавливается с ошибкой. По
     * умолчанию 2 и 7 ГБ. У папки они свои, в ArchiveFolderOptions.
     */
    void setArchiveSpaceGuard(qint64 minFreeBytes, qint64 warnFreeBytes);

    /*
     * Метки в текущем файле архива: unimon показывает их на шкале и в панели
     * меток (автор "программа"), агент через MCP читает их. Возвращают номер
     * метки, 0 и текст в error - если архив не пишется или файл меток не записался.
     * signal - путь сигнала, к которому относится метка; можно пусто.
     */
    int addMark(const QString &text, const QString &signal = QString(), QString *error = nullptr);
    int addMarkAt(qint64 wallMs, const QString &text, const QString &signal = QString(), QString *error = nullptr);
    int addIntervalMark(qint64 startWallMs, qint64 endWallMs, const QString &text, const QString &signal = QString(),
                        QString *error = nullptr);

    /*
     * Описание текущего файла архива: стенд, версия прошивки, что проверялось. В
     * папке оно пишется в текущую часть и в каждую следующую, пока архив не
     * остановлен: каждая часть самодостаточна.
     */
    bool setArchiveNote(const QString &note, QString *error = nullptr);

    /* ---- Настройки ---- */

    /* Как часто приходят valuesChanged и проверяется связь; по умолчанию 20 Гц (1..100). */
    void setUpdateRateHz(int hz);

    /* Через сколько молчания устройство считается без связи; по умолчанию 3000 мс. */
    void setLinkTimeoutMs(int ms);

    /* Свой таймаут для устройства; ms <= 0 - снова общий. */
    void setDeviceLinkTimeoutMs(const QString &device, int ms);

    /* Текущий момент на оси, мкс. */
    TimeUs now() const;

    /* Для тестов: f выполняется с записью архива в потоке ввода-вывода (часы, свободное место). */
    void configureArchive(const std::function<void(ArchiveFolder *)> &f);

signals:
    /* Источник открыт или закрыт; error пуст, если всё в порядке. Закрытие с ошибкой - источник отказал сам. */
    void sourceStateChanged(um::SourceKind kind, const QString &id, bool open, const QString &error);

    /*
     * Источник отказал сам и ждёт переподключения (только при setAutoReconnect(true)).
     * Дальше - sourceStateChanged(open == true), когда он вернётся, или закрытие
     * без ошибки, если его закрыли командой.
     */
    void sourceWaiting(um::SourceKind kind, const QString &id, const QString &error);

    /* Счёт COM-порта с открытия; раз в секунду, если изменился. Байты без сообщений - не та скорость. */
    void serialStats(const QString &port, quint64 bytes, quint64 messages, quint64 badFrames);

    /* Списки интерфейсов (см. watchInterfaces). */
    void adaptersChanged(const QVector<um::NetAdapter> &adapters, const QString &error);
    void serialPortsChanged(const QVector<um::NetAdapter> &ports, const QString &error);

    /*
     * Архив начат, закрыт или оборвался (error не пуст: кончилось место, отказал
     * диск). В папке - про каждую часть; если не открылась следующая часть, path -
     * папка.
     */
    void archiveStateChanged(bool recording, const QString &path, const QString &error);

    /* Архив в папку: часть начата, закрыта, удалена кольцом (вместе с её файлом меток и индексом). */
    void archivePartStarted(const QString &path);
    void archivePartClosed(const QString &path);
    void archivePartDeleted(const QString &path);

    /*
     * Индекс закрытой части или файла архива (<файл>.umidx, см. unimon/io/partindex.h)
     * построен в фоне (ok) или не построен (error). Индекс строится в отдельном
     * потоке с низким приоритетом после закрытия каждой части и каждого файла
     * startArchive; следующий файл startArchive продолжает предыдущий.
     */
    void archivePartIndexed(const QString &path, bool ok, const QString &error);

    /* Свободного места меньше порога предупреждения; один раз, пока место снова не освободится. */
    void archiveSpaceLow(qint64 freeBytes);

private:
    friend class MonitorCore;

    template <class F>
    void core(F &&f);

    void applyDelta(const Delta &delta) { apply(delta); }
    int addMarkImpl(qint64 startWallMs, qint64 endWallMs, bool interval, const QString &text, const QString &signal,
                    QString *error);

    std::unique_ptr<SourceSet> m_sources;
    QThread m_coreThread;
    MonitorCore *m_core;
    AdapterWatcher *m_adapterWatcher = nullptr;
    AdapterWatcher *m_portWatcher = nullptr;
    QString m_archivePath;
    QString m_archiveFolder;
    TimeUs m_origin = 0;
};

} // namespace um
