#pragma once

/*
 * Связывает части приёма: источники и запись работают в потоке ввода-вывода
 * (SourceSet), разбор и реестр - в потоке интерфейса. Метку времени ПК датаграмма
 * получает ещё в потоке ввода-вывода, поэтому занятость интерфейса на время не
 * влияет.
 *
 * Здесь же живёт понятие захвата. Захват начинается, когда включается первый
 * источник: предыдущий захват стирается, время идёт с нуля. Когда выключается
 * последний источник, захват останавливается и остаётся на экране. Источник,
 * который ждёт переподключения (setAutoReconnect), считается включённым: захват
 * идёт, даже если ждут все.
 *
 * Всё принятое за захват пишется сырым потоком на диск (setRecordMode):
 *   - во временный файл (по умолчанию): сохранить захват - значит скопировать
 *     этот файл;
 *   - в папку архива (ArchiveFolder): части по времени и размеру, пределы
 *     кольца. Захват уже на диске, поэтому несохранённым не считается, а
 *     "сохранить" его нельзя - части открываются одним захватом (openCaptures).
 * В обоих случаях, когда на диске остаётся меньше минимума свободного места,
 * запись останавливается (recordError), а захват на экране идёт дальше.
 * Открыть захват - прогнать файлы через конвейер приёма.
 */

#include "unimon/core/ingest.h"
#include "unimon/core/marks.h"
#include "unimon/core/registry.h"
#include "unimon/io/archivefolder.h"
#include "unimon/io/archivereader.h"
#include "unimon/io/recorder.h"

#include <QLockFile>
#include <QObject>
#include <QSet>

#include <functional>
#include <memory>

namespace um {

class SerialSource;
class SourceSet;

class Engine : public QObject
{
    Q_OBJECT

public:
    enum class CaptureState {
        Empty,   // ничего не принято и не открыто
        Running, // источники включены, время идёт
        Stopped, // источники выключены, принятое осталось
        File,    // показан захват, открытый из файла
    };

    /* Куда пишется принятое. */
    enum class RecordMode {
        TempFile, // во временный файл; сохраняет пользователь
        Folder,   // в папку архива частями
    };

    explicit Engine(QObject *parent = nullptr);
    ~Engine() override;

    Registry *registry() { return &m_registry; }

    /*
     * Метки захвата и его описание. Относятся к захвату: новый захват и очистка их
     * стирают. У захвата из файла они читаются из файла меток рядом с ним
     * (MarkStore::markFileFor) и пишутся туда же при каждом изменении; у принятого
     * захвата - живут в памяти, пока его не сохранят, а после сохранения ведутся в
     * файле рядом с сохранённым.
     */
    MarkStore *marks() { return &m_marks; }

    /*
     * Файл, в который сейчас пишутся метки; пусто - метки только в памяти. У
     * захвата из нескольких файлов - файл меток первого файла, а метки
     * раскладываются по файлам меток всех файлов (см. openCaptures).
     */
    QString marksFile() const { return m_marksPath; }
    const Ingest *ingest() const { return &m_ingest; }

    /*
     * Источники. Вызовы дожидаются потока ввода-вывода: к возврату источник уже
     * открыт или уже отказал, а захват начат или остановлен.
     */
    void startUdp(quint16 port);
    void stopUdp();

    void setHsrPort(quint16 port);
    void openAdapter(const QString &id, const QString &description);
    void closeAdapter(const QString &id);

    /* Последовательный порт, только приём. Отказ приходит сигналом serialStateChanged. */
    void openSerial(const QString &port, int baud);
    void closeSerial(const QString &port);

    void stopSources();

    /*
     * Порт или карта пропали из списка системы, а источник мог этого и не
     * заметить. С переподключением источник ждёт возвращения (сигналы
     * serialWaiting, adapterWaiting), без него закрывается, как closeSerial и
     * closeAdapter. true - источник ждёт.
     */
    bool serialGone(const QString &port);
    bool adapterGone(const QString &id);

    /*
     * Переподключать пропавшие COM-порты и сетевые карты (см. SourceSet::setAutoReconnect);
     * по умолчанию выключено. Можно менять на ходу. Ждущий источник захват не
     * останавливает; выключение на ходу закрывает ждущие источники.
     */
    void setAutoReconnect(bool on);
    bool autoReconnect() const;

    CaptureState captureState() const { return m_state; }

    bool sourcesActive() const { return m_udpOn || !m_adapters.isEmpty() || !m_serials.isEmpty(); }

    /* Источник последовательных портов: тесты подставляют ему своё устройство вместо порта. */
    SerialSource *serialSource();

    /*
     * Куда писать следующие захваты. У временного файла из options берутся только
     * пределы места (minFreeBytes, warnFreeBytes, на диске временного файла); у
     * папки - всё. Пока захват идёт, не меняется: false и текст в error.
     */
    bool setRecordMode(RecordMode mode, const ArchiveFolderOptions &options, QString *error = nullptr);
    RecordMode recordMode() const { return m_recordMode; }
    ArchiveFolderOptions recordOptions() const { return m_recordOptions; }

    /* Текущий захват пишется в папку архива (начат в этом режиме, и папка открылась). */
    bool isFolderCapture() const { return m_folderCapture; }

    /* Папка, в которую пишется (писался) текущий захват; пусто, если он не в папке. */
    QString captureFolder() const { return m_folderCapture ? m_captureFolder : QString(); }

    /* Состояние записи на диск: папка, текущая часть, объём, свободное место. */
    ArchiveStatus archiveStatus() const { return m_archiveStatus; }

    /* Для тестов: f выполняется с записью в потоке ввода-вывода (часы, свободное место, период проверки). */
    void configureArchive(const std::function<void(ArchiveFolder *)> &f);

    /*
     * В захвате есть принятые данные, которых нет в файле: новый захват или
     * открытие файла их сотрёт. Идущий захват во временный файл считается
     * несохранённым всегда - после сохранения на ходу он продолжает пополняться.
     * Захват в папку архива уже на диске: он несохранённый, только если запись
     * остановилась (recordError).
     */
    bool hasUnsavedCapture() const;

    /*
     * Файл открытого захвата; пусто, если захват не из файла. У захвата из
     * нескольких файлов - первый по времени.
     */
    QString captureFile() const { return m_capturePath; }

    /* Все файлы открытого захвата по времени; пусто, если захват не из файла. */
    QStringList captureFiles() const;

    /* Файлы открытого захвата с их местом на оси (см. planCaptureFiles); пусто, если захват не из файла. */
    QVector<CapturePart> captureParts() const { return m_parts; }

    /* Когда начат захват, мс от 1970 (UTC); 0, если захвата нет. */
    qint64 captureStartWallMs() const { return m_startWallMs; }

    /*
     * Почему захват не пишется на диск (не открылся файл, кончилось место); пусто,
     * если пишется. Захват во временный файл с такой ошибкой сохранить нельзя: в
     * файле не всё, что на экране.
     */
    QString recordError() const { return m_recordError; }

    /* Замечание к открытому файлу (например, что он оборван); пусто, если всё в порядке. */
    QString captureNote() const { return m_captureNote; }

    /* Стирает принятое. Идущий захват начинается заново с нуля. */
    void clearCapture();

    /*
     * Выключает источники и показывает захват из файла. Если файл не открылся
     * или это не захват, текущее состояние не меняется. Оборванный или
     * испорченный в середине файл показывается до места порчи, см. captureNote().
     */
    bool openCapture(const QString &path, QString *error = nullptr);

    /*
     * То же для нескольких последовательных файлов, открытых как один захват
     * (архив, нарезанный по времени, или захваты, сохранённые один за другим):
     * файлы встают на общую ось по времени начала записи, см. planCaptureFiles.
     * Перекрывающиеся по времени файлы и повтор файла - ошибка, состояние тогда
     * не меняется. Оборванный файл в середине показывается до места порчи, дальше
     * идёт следующий; замечание - в captureNote(). Один файл - то же, что
     * openCapture.
     *
     * Метки читаются из файлов меток всех файлов и ведутся в них же (PartMarks):
     * новая метка пишется в файл меток того файла, в который попадает. Описание
     * захвата из нескольких файлов при правке пишется в первый файл.
     */
    bool openCaptures(const QStringList &paths, QString *error = nullptr);

    /*
     * Открывает большой архив по участкам (ArchiveReader): индексы частей
     * (недостающие строятся, progress - ход и отмена) и весь период, без разбора
     * данных. В реестре - очертание архива (ArchiveReader::fillOutline):
     * устройства с интервалами приёма за весь период, сигналы с описанием и
     * значением на конец архива, без истории; подробные участки грузят по
     * запросу (archive()->loadWindow, ArchiveWindowLoader). Метки и файлы - как у
     * openCaptures; одним файлом такой архив не сохраняется. Если архив не
     * открылся или прервано, текущее состояние не меняется.
     */
    bool openArchive(const QStringList &paths, const ArchiveOptions &options = ArchiveOptions(),
                     const IndexProgress &progress = IndexProgress(), QString *error = nullptr);

    /*
     * То же с уже открытым читателем (например, открытым в другом потоке с полосой
     * хода): архив больше никто не меняет, дальше он только читается. false -
     * читатель не открыт (состояние не меняется).
     */
    bool openArchive(std::shared_ptr<ArchiveReader> reader, QString *error = nullptr);

    /* Архив, открытый openArchive; иначе nullptr. */
    std::shared_ptr<const ArchiveReader> archive() const { return m_archive; }

    /*
     * Копирует захват в файл; идущий захват при этом продолжается. Захват из
     * нескольких файлов пишется одним файлом (writeMergedCapture) вместе с общим
     * файлом меток, и дальше он - захват из этого одного файла. Захват в папку
     * архива не сохраняется: он уже там (false и объяснение в error).
     *
     * Метки захвата в папку пишутся сразу в файлы меток частей (PartMarks): метка -
     * в файл той части, в которую попадает её начало. Часть, удалённая кольцом,
     * уносит свои метки и из захвата.
     */
    bool saveCapture(const QString &path, QString *error = nullptr);

signals:
    void udpStateChanged(bool listening, quint16 port, const QString &error);
    void adapterStateChanged(const QString &id, bool open, const QString &error);
    void serialStateChanged(const QString &port, bool open, const QString &error);

    /* Источник отказал сам и ждёт переподключения; вернётся - придёт открытие. */
    void adapterWaiting(const QString &id, const QString &error);
    void serialWaiting(const QString &port, const QString &error);

    /* Счёт порта с открытия: байты, сообщения, отброшенные кадры. Раз в секунду, если изменился. */
    void serialStats(const QString &port, quint64 bytes, quint64 messages, quint64 badFrames);

    /* Изменилось состояние захвата, его файл или ошибка записи. */
    void captureChanged();

    /* На диске записи свободно меньше порога предупреждения; один раз, пока место не освободится. */
    void spaceLow(qint64 freeBytes);

private:
    TimeUs startRecording(QString *error);
    void beginCapture(TimeUs originMono, const QString &recordError);
    void endCaptureIfIdle();

    void onLiveDatagrams(const QVector<um::Datagram> &batch);
    void onAdapterState(const QString &id, bool open, const QString &error);
    void onSerialState(const QString &port, bool open, const QString &error);
    void onRecorderState(bool recording, const QString &path, const QString &error);
    void onPartStarted(const QString &path, qint64 startMonoUs);
    void onPartDeleted(const QString &path);

    void onMarksChanged();

    /* Пишет метки в файл path; пустое хранилище файл убирает, чтобы не оставлять чужих меток. */
    bool writeMarks(const QString &path, QString *error);

    /* Метки открытого захвата из файлов меток рядом с его файлами (m_parts, m_capturePath). */
    void loadCaptureMarks();

    /* Сохраняет захват из нескольких файлов одним файлом path и переходит на него. */
    bool saveMerged(const QString &path, QString &error);

    Registry m_registry;
    Ingest m_ingest;
    MarkStore m_marks;
    QString m_marksPath;
    PartMarks m_partMarks;     // у захвата из нескольких файлов: метки по файлам частей
    bool m_marksQuiet = false; // идёт загрузка меток: в файл их писать не надо

    std::unique_ptr<SourceSet> m_sources;

    /* Что включено, по мнению потока интерфейса; ждущие переподключения - тоже. */
    bool m_udpOn = false;
    QSet<QString> m_adapters;
    QSet<QString> m_serials;

    CaptureState m_state = CaptureState::Empty;
    bool m_saved = false;      // остановленный захват уже сохранён в файл
    bool m_acceptLive = false; // датаграммы источников относятся к тому, что сейчас в реестре
    TimeUs m_origin = 0;
    qint64 m_startWallMs = 0;
    QString m_tempPath;
    QString m_capturePath;
    QVector<CapturePart> m_parts; // файлы открытого захвата
    std::shared_ptr<ArchiveReader> m_archive; // архив, открытый по участкам
    QString m_recordError;
    QString m_captureNote;

    RecordMode m_recordMode = RecordMode::TempFile;
    ArchiveFolderOptions m_recordOptions;
    bool m_folderCapture = false; // текущий захват пишется в папку архива
    QString m_captureFolder;
    ArchiveStatus m_archiveStatus;

    /* Пока замок держится, другой запуск программы не сочтёт временный файл брошенным. */
    std::unique_ptr<QLockFile> m_tempLock;
};

} // namespace um
