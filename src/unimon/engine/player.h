#pragma once

/*
 * Воспроизведение архива для программы-хоста: то же состояние модулей, что
 * отдаёт живой Monitor (StateView), только на выбранной позиции файла.
 *
 * Небольшой архив (.umrec, например записанный Monitor::startArchive) читается
 * целиком при open(): дальше состояние на любой позиции находится поиском по
 * истории, поэтому перемотка в любую сторону мгновенная. Большой архив (папка
 * за месяцы) читается по участкам (ArchiveReader, io/archivereader.h): при
 * open() - только индексы частей, на позиции держится подробный участок вокруг
 * неё; переход к любому моменту - контрольная точка не дальше минуты до него и
 * разбор вперёд, при воспроизведении участок продолжается. Состояние на позиции
 * в обоих способах одно и то же (см. setArchiveMode). Позиция - мкс от начала
 * файла; ноль по календарю - originWallMs().
 *
 * Что сообщается:
 *   - после open(): cleared(), затем deviceAdded и signalAdded для всего, что есть
 *     в файле, и значения на позиции 0;
 *   - при движении позиции: valuesChanged для сигналов, у которых на новой позиции
 *     другое значение (в том числе ставших valid == false при перемотке назад),
 *     deviceLinkChanged;
 *   - deviceRestarted - только при воспроизведении (play) через момент перезапуска,
 *     не при seek: перемотка не "проживает" промежуток.
 * Пропадание поля по смене схемы при воспроизведении не сообщается: сигналы файла
 * есть всё время.
 *
 * Живёт в потоке хоста; open() разбирает файл (по участкам - строит недостающие
 * индексы частей) в этом же потоке: час захвата - порядка секунд, у архива с
 * индексами - доли секунды. Подробное описание - docs/library.md.
 */

#include "unimon/core/csvexport.h"
#include "unimon/core/ingest.h"
#include "unimon/core/marks.h"
#include "unimon/core/registry.h"
#include "unimon/engine/stateview.h"
#include "unimon/io/archivereader.h"

#include <QElapsedTimer>
#include <QStringList>
#include <QTimer>

#include <memory>
#include <vector>

namespace um {

class Player : public StateView
{
    Q_OBJECT

public:
    struct Interval {
        TimeUs startUs = 0;
        TimeUs endUs = 0;
    };

    /* Шкала устройства для отрисовки таймлайна. */
    struct DeviceTimeline {
        QString device;
        QVector<Interval> reception; // интервалы непрерывного приёма; между ними связи не было
        QVector<TimeUs> restarts;    // моменты перезапуска
    };

    /* Как открывать архив. */
    enum class ArchiveMode {
        Auto,    // по участкам, если файлы вместе больше kWholeLimitBytes и индексы есть или построились; иначе целиком
        Whole,   // целиком в память, как раньше
        ByParts, // по участкам (ArchiveReader)
    };

    static constexpr qint64 kWholeLimitBytes = qint64(256) * 1024 * 1024;

    explicit Player(QObject *parent = nullptr);
    ~Player() override;

    /*
     * Открывает файл и встаёт на его начало (воспроизведение на паузе). false и
     * текст в error, если файл не открылся или это не захват; открытый раньше файл
     * тогда остаётся. Оборванный файл открывается до места обрыва, см. fileNote().
     */
    bool open(const QString &path, QString *error = nullptr);

    /*
     * Открывает несколько последовательных файлов архива как один (например,
     * архив, нарезанный Monitor::startArchive): файлы встают на общую ось по
     * времени начала записи, промежуток между ними - время без данных (связь
     * Silent). Порядок в paths не важен. Перекрывающиеся по времени файлы и повтор
     * файла - ошибка, открытый раньше архив тогда остаётся. Оборванный файл в
     * середине читается до места обрыва, дальше идёт следующий (fileNote()).
     * Позиция - мкс от начала первого файла. См. planCaptureFiles в io/recorder.h.
     */
    bool open(const QStringList &paths, QString *error = nullptr);
    void close();

    bool isOpen() const { return !m_files.isEmpty(); }

    /* Открытый файл; у архива из нескольких файлов - первый по времени. */
    QString file() const { return m_files.value(0); }

    /* Все открытые файлы по времени. */
    QStringList files() const { return m_files; }

    /* Замечание к файлу (оборван, метки не прочитаны, части без индекса); пусто, если всё в порядке. */
    QString fileNote() const { return m_fileNote; }

    /*
     * Способ открытия следующих архивов; по умолчанию Auto. По участкам open()
     * строит недостающие индексы частей (.umidx рядом с ними; архивы, записанные
     * Monitor, их уже имеют), history(), nextChange(), exportCsv() разбирают
     * нужный участок по запросу, packets и lostPackets у устройств - за весь
     * архив по индексам.
     */
    void setArchiveMode(ArchiveMode mode) { m_mode = mode; }
    ArchiveMode archiveMode() const { return m_mode; }

    /* Настройки чтения по участкам (индексы, кэш); для следующих open(). */
    void setArchiveOptions(const ArchiveOptions &options) { m_archiveOptions = options; }

    /* Открытый архив читается по участкам. */
    bool isByParts() const { return m_reader != nullptr; }

    /* Читатель открытого по участкам архива (весь период, сводка, участки); иначе nullptr. */
    std::shared_ptr<const ArchiveReader> archive() const { return m_reader; }

    /*
     * Метки и описание из файла меток рядом с архивом. У архива из нескольких
     * файлов - метки всех файлов, сдвинутые на общую ось и пронумерованные заново
     * (см. PartMarks в core/marks.h).
     */
    QVector<Mark> marks() const { return m_marks.marks(); }
    QString note() const { return m_marks.note(); }

    /* ---- Таймлайн ---- */

    TimeUs duration() const { return m_duration; }
    TimeUs position() const { return m_position; }

    /* Переходит на позицию (ограничивается началом и концом файла). Воспроизведение продолжается с неё. */
    void seek(TimeUs positionUs);

    /* Воспроизведение со скоростью speed(). С конца файла начинает сначала. */
    void play();
    void pause();
    bool isPlaying() const { return m_timer.isActive(); }

    /* Скорость воспроизведения: 1 - реальное время, 10 - вдесятеро быстрее. */
    void setSpeed(double speed);
    double speed() const { return m_speed; }

    /* Шкалы устройств: интервалы приёма и перезапуски. */
    QVector<DeviceTimeline> timeline() const;

    /* Ближайшая смена значения сигнала строго после / строго до момента; -1, если нет. */
    TimeUs nextChange(const QString &path, TimeUs afterUs) const;
    TimeUs previousChange(const QString &path, TimeUs beforeUs) const;

    /*
     * Значение сигнала на момент fromUs (если есть) и все смены до toUs
     * включительно, не больше maxCount - для графика или списка событий.
     */
    QVector<Value> history(const QString &path, TimeUs fromUs, TimeUs toUs, int maxCount = 100000) const;

    /*
     * История сигналов файла в CSV: формы, колонки и участок - см. core/csvexport.h.
     * Участок и время в файле - на оси options.timeMode; позиции Player - это время
     * ПК, для совпадения с ними задайте TimeMode::Pc. Файл пишется целиком или не
     * пишется. false и текст в error, если файл архива не открыт, сигнала нет,
     * записать не удалось или progress отменил экспорт.
     */
    bool exportCsv(const QString &path, const CsvExportOptions &options, QString *error = nullptr,
                   const CsvProgress &progress = CsvProgress()) const;

    /* ---- Настройки ---- */

    /* Как часто идёт позиция при воспроизведении; по умолчанию 20 Гц (1..100). */
    void setUpdateRateHz(int hz);

    /* Через сколько молчания устройство считается без связи; по умолчанию 3000 мс. */
    void setLinkTimeoutMs(int ms);
    void setDeviceLinkTimeoutMs(const QString &device, int ms);

signals:
    void positionChanged(um::TimeUs positionUs);
    void playingChanged(bool playing);

    /* Воспроизведение дошло до конца файла и встало на паузу. */
    void finished();

private:
    /* Устройство, о котором сообщено хосту. */
    struct Device {
        QString name;
        QString origin;
        int archiveId = -1; // номер у читателя архива (по участкам); -1 - сегменты и счёт из реестра
    };

    /* Сигнал, о котором сообщено хосту, и показанное значение. */
    struct Shown {
        QString path;
        int id = -1;        // номер в текущем реестре (целиком - реестр файла, по участкам - участка)
        bool valid = false; // показанный отсчёт: есть ли и его время и значение
        TimeUs pc = 0;
        qint64 value = 0;
    };

    void openByParts(const std::shared_ptr<ArchiveReader> &reader);

    /* Общее после разбора: файлы, метки, устройства и сигналы, значения на позиции 0. */
    void finishOpen(const QVector<CapturePart> &parts, qint64 originWallMs, const QString &note);

    /* Переносит состояние на позицию to; played - позиция прошла путь от from воспроизведением. */
    void moveTo(TimeUs to, bool played);
    void onTick();

    /* По участкам: участок, в котором есть позиция to (продолжить при воспроизведении или загрузить). */
    void ensureWindow(TimeUs to, bool played);

    /* Реестр, из которого берутся значения: файла целиком или текущего участка. */
    const Registry &current() const;

    /* Номера сигналов и устройств в текущем реестре; новые сигналы и устройства участка - в delta. */
    void bindCurrent(Delta *delta);

    /* Последний отсчёт истории с временем не позже t; -1, если такого нет. */
    static int indexAt(const SignalSeries &series, TimeUs t);

    const QVector<ClockSegment> &segmentsOf(int device) const;
    DeviceState deviceAt(int device, TimeUs t) const;
    TimeUs timeoutFor(const QString &device) const { return m_deviceTimeout.value(device, m_timeout); }

    Registry m_registry;
    Ingest m_ingest;
    MarkStore m_marks;
    QStringList m_files;
    QString m_fileNote;

    ArchiveMode m_mode = ArchiveMode::Auto;
    ArchiveOptions m_archiveOptions;
    std::shared_ptr<ArchiveReader> m_reader;
    std::unique_ptr<ArchiveWindow> m_window;
    quint64 m_generation = 0;      // меняется с каждым новым участком
    quint64 m_boundGeneration = 0; // участок, к которому привязаны номера в m_shown и m_deviceIds
    int m_boundSignals = -1;
    int m_boundDevices = -1;

    TimeUs m_duration = 0;
    TimeUs m_position = 0;
    double m_speed = 1.0;

    QTimer m_timer;
    QElapsedTimer m_clock;
    TimeUs m_playFrom = 0; // позиция, с которой идёт отсчёт m_clock

    TimeUs m_timeout = 3000000;
    QHash<QString, TimeUs> m_deviceTimeout;

    std::vector<Shown> m_shown;  // сигналы в порядке сообщения хосту
    QHash<QString, int> m_shownByPath;
    QVector<Device> m_devices;  // устройства в порядке сообщения хосту
    QVector<int> m_deviceIds;   // по устройству: номер в текущем реестре или -1
    QVector<LinkState> m_links; // по устройству
};

} // namespace um
