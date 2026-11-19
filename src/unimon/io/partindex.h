#pragma once

/*
 * Индекс части захвата: файл <часть>.umidx рядом с файлом части (например,
 * unimon_2026-11-19_14-00-00.umrec.umidx). По нему архив за месяцы читается по
 * участкам, не разбирая всё с начала:
 *
 *   - контрольные точки (по умолчанию раз в 60 с времени захвата и в начале
 *     части): состояние реестра и конвейера приёма на границе блока UMREC2.
 *     Разбор с блока контрольной точки после PartIndex::restore даёт для
 *     дальнейшего времени ровно то же, что разбор архива с самого начала: те же
 *     значения, метки времени, эпохи и перезапуски, тот же счёт потерь и повторов;
 *   - сводка по интервалам (по умолчанию минута времени ПК от начала части): у
 *     сигнала - число смен, наименьший и наибольший сохранённый ключ (у строк не
 *     считаются), значение на конец интервала; у устройства - пакеты, потери,
 *     повторы, данные без схемы; кроме того - сегменты приёма устройств за
 *     часть (интервалы, эпохи, перезапуски).
 *
 * Что входит в контрольную точку (минимальный полный набор, см. saveState у
 * классов): Registry::State - устройства (имя, источник, часы DeviceClock::State,
 * счётчики DeviceStats), группы (число записей), сигналы (описание, таблица строк,
 * хвост истории SignalSeries::Tail: последний отсчёт с поколением, последний
 * приём, счётчики); Ingest::State - по каждому потоку устройства схема и
 * привязка записей к сигналам, начатая сборка схемы, придержанные сообщения,
 * последний номер сообщения и последние 64 сообщения (повторы), владельцы имён
 * устройств, общие счётчики. Не входят: история сигналов кроме последнего
 * отсчёта, часы захвата реестра, предел объёма истории (обрезка истории по
 * пределу после восстановления может пойти иначе, чем при разборе с начала).
 *
 * Части одного архива сцеплены: состояние на начало части - состояние на конец
 * предыдущей части (её индекса), если она есть и части складываются на одну ось
 * (planCaptureFiles: без перекрытия; промежуток между частями - время без
 * данных). Тогда редко меняющиеся сигналы известны с начала части - как при
 * открытии всего архива одним захватом (loadCaptureParts). Иначе часть
 * начинается с нуля, как открытая отдельно. Предыдущая часть - соседняя в списке
 * частей, который передан ensurePartIndexes, или (ensurePartIndex) предыдущая
 * часть той же папки и приставки (archiveParts) либо файл, названный явно.
 * В индексе записано, от какой части (её опознание и сумма её индекса)
 * получено начальное состояние: по этому видно, годится ли оно.
 *
 * Все времена в индексе - время ПК части, мкс от её начала (как у части,
 * открытой отдельно); на общую ось архива их переносит сдвиг части
 * (CapturePart::offsetUs), см. restore.
 *
 * Индекс строится только для UMREC2 (контрольная точка ссылается на блок) и
 * только для закрытой части; часть без оглавления (оборванная аварией)
 * индексируется при открытии, если она не менялась последние liveQuietMs - иначе
 * считается, что её ещё пишут. Индекс, не сходящийся с частью (размер,
 * заголовок, оглавление), испорченный или построенный с другими настройками,
 * не используется и строится заново.
 *
 * Формат .umidx (little-endian):
 *   заголовок: 8 байт "UMIDX1\r\n", u32 длина тела заголовка H, тело заголовка
 *              (H байт), u32 CRC32 от "UMIDX1" до конца тела;
 *   тело заголовка (str - как в разделах, см. ниже):
 *              опознание части: str имя файла, i64 размер, u8 версия формата,
 *              i64 начало по календарю (мс), i64 начало по монотонным часам (мкс),
 *              u8 закрыта (оглавление в концовке), u32 число блоков, u32 CRC32
 *              оглавления (у закрытой - сумма из самого оглавления, у оборванной -
 *              от найденных заголовков блоков);
 *              u8 есть предыдущая часть; если есть - её опознание, u32 сумма
 *              содержимого её индекса, i64 сдвиг начала этой части от её начала;
 *              i64 период контрольных точек, i64 длина интервала сводки (мкс);
 *              u32 разобрано блоков, u8 часть испорчена (чтение кончилось порчей);
 *              u32 сумма содержимого (CRC32 распакованных разделов);
 *              u32 длина разделов до сжатия, u32 после сжатия;
 *   разделы:   сжатые zlib (qCompress: u32 big-endian длина до сжатия и поток
 *              zlib), затем u32 CRC32 сжатых байт. Внутри подряд разделы: 4 байта
 *              имени, u32 длина, данные.
 *   Числа внутри разделов: var - беззнаковое LEB128, svar - знаковое (zigzag),
 *   str - var длина и UTF-8, bytes - var длина и байты.
 *     DICT  словари перечислений: var N; у каждого var M и M раз svar значение, str имя
 *     DESC  описания сигналов: var N; у каждого u8 вид, var разрядность, svar словарь
 *           (-1 - нет), str единица, f64 масштаб, f64 смещение, u8 вид числа
 *     SCHM  схемы устройств: var N; у каждой bytes тело (разбирается заново)
 *     TEXT  таблицы строк: var N; у каждой var M и M раз str
 *     STRC  устройства, группы и сигналы на конец части (номера - как в реестре):
 *           var D, D раз str имя и str источник; var G, G раз var устройство и
 *           str имя; var S, S раз var группа, str имя, var описание, svar таблица
 *           строк (-1 - нет)
 *     CKPT  контрольные точки: var N; у каждой var блок, svar время, var место и
 *           var длина её состояния в STAT. Первая - начало части (время 0),
 *           последняя - конец (блок = число разобранных блоков)
 *     STAT  состояния контрольных точек подряд: устройства, группы и сигналы -
 *           первые D, G, S из STRC; у устройства счётчики и часы, у группы число
 *           записей, у сигнала описание, таблица строк и сколько в ней строк,
 *           хвост истории; затем конвейер: счётчики, потоки, владельцы имён
 *           (подробно - writeState в partindex.cpp)
 *     SUMS  сводка: svar первый интервал, var число интервалов; значения на начало
 *           части: var S0, S0 раз u8 известно и svar значение; по каждому
 *           интервалу: var число сигналов со сменами, у каждого var прибавка
 *           номера, var (смены << 1 | есть мин-макс), svar последнее, при мин-макс
 *           svar (мин - последнее) и svar (макс - последнее); var число устройств,
 *           у каждого var прибавка номера, var пакеты, потери, повторы, без схемы
 *     SEGS  сегменты приёма за часть: var D; у устройства var K и K раз svar
 *           начало и конец по ПК, svar начало и конец по устройству, svar сдвиг,
 *           var эпоха
 *
 * Строятся индексы в фоне (PartIndexer: один поток с низким приоритетом на
 * процесс) после закрытия части - запись в папку архива (ArchiveFolder) и файлы
 * Monitor::startArchive - и по запросу читателя (ensurePartIndexes,
 * ensurePartIndex) с ходом и отменой; umrec_convert --index строит их для
 * указанных файлов.
 */

#include "unimon/core/deviceclock.h"
#include "unimon/core/ingest.h"
#include "unimon/core/registry.h"
#include "unimon/io/recorder.h"

#include <QHash>
#include <QMutex>
#include <QObject>
#include <QStringList>
#include <QVector>
#include <QWaitCondition>

#include <atomic>
#include <functional>
#include <limits>
#include <memory>

class QThread;

namespace um {

constexpr TimeUs kIndexCheckpointUs = 60000000; // период контрольных точек по умолчанию
constexpr TimeUs kIndexBucketUs = 60000000;     // интервал сводки по умолчанию

/* По чему индекс сверяется со своей частью: изменилась часть - индекс негоден. */
struct PartIdentity {
    QString fileName;
    qint64 size = 0;
    int version = 0;          // 1 - UMREC1, 2 - UMREC2
    qint64 startWallMs = 0;
    TimeUs startMonoUs = 0;
    bool closed = false;      // в концовке есть оглавление: запись закончена как положено
    quint32 blocks = 0;
    quint32 tailCrc = 0;      // CRC32 оглавления; у оборванной части - от найденных заголовков блоков

    bool operator==(const PartIdentity &o) const
    {
        return fileName == o.fileName && size == o.size && version == o.version && startWallMs == o.startWallMs
               && startMonoUs == o.startMonoUs && closed == o.closed && blocks == o.blocks && tailCrc == o.tailCrc;
    }

    bool operator!=(const PartIdentity &o) const { return !(*this == o); }
};

/* Опознание файла захвата: заголовок и концовка (у оборванного - проход по заголовкам блоков). */
bool readPartIdentity(const QString &path, PartIdentity *out, QString *error = nullptr);

struct PartIndexOptions {
    TimeUs checkpointUs = kIndexCheckpointUs;
    TimeUs bucketUs = kIndexBucketUs;

    /* Часть без оглавления, менявшаяся позже стольких мс назад, считается пишущейся: индекс не строится. */
    int liveQuietMs = 10000;
};

/* Контрольная точка: с какого блока продолжать разбор и с какого времени части действует состояние. */
struct PartCheckpoint {
    int block = 0;     // номер блока; число разобранных блоков - конец части
    TimeUs timeUs = 0; // время части (мкс от её начала): начало блока; у первой точки - 0
};

/* Сигнал за интервал сводки. */
struct SignalBucket {
    qint64 bucket = 0;    // номер интервала от начала части: время [bucket * длина, (bucket + 1) * длина)
    bool known = false;   // значение на конец интервала известно (сигнал уже принимался)
    quint32 changes = 0;  // сколько отсчётов легло в историю за интервал (смены значения)
    bool hasRange = false; // min и max посчитаны (есть смены и сигнал не строковый)
    qint64 min = 0;       // наименьший и наибольший сохранённый ключ за интервал (см. value.h)
    qint64 max = 0;
    qint64 last = 0;      // значение на конец интервала: последний отсчёт интервала или прежнее
};

/* Устройство за интервал сводки: прибавка счётчиков DeviceStats. */
struct DeviceBucket {
    qint64 bucket = 0;
    quint64 packets = 0;
    quint64 lostPackets = 0;
    quint64 duplicates = 0;
    quint64 undecoded = 0;
};

class PartIndex
{
public:
    PartIndex();
    ~PartIndex();
    PartIndex(const PartIndex &) = delete;
    PartIndex &operator=(const PartIndex &) = delete;

    /* Файл индекса части: <часть>.umidx. */
    static QString pathFor(const QString &partPath);

    /*
     * Читает индекс. headerOnly - только заголовок (опознание, сцепление,
     * настройки), разделы не распаковываются (их сумма проверяется): чтобы
     * проверить, годен ли индекс. false и текст в error, если файл не прочитался,
     * испорчен или не индекс.
     */
    bool load(const QString &indexPath, QString *error = nullptr, bool headerOnly = false);

    bool isLoaded() const { return m_loaded; }
    bool hasData() const { return m_loaded && !m_headerOnly; }

    const PartIdentity &part() const { return m_part; }

    /* Начальное состояние получено из конца индекса предыдущей части. */
    bool hasPredecessor() const { return m_hasPredecessor; }
    const PartIdentity &predecessor() const { return m_predecessor; }
    quint32 predecessorContentCrc() const { return m_predecessorCrc; }
    TimeUs predecessorDeltaUs() const { return m_predecessorDelta; }

    /* Сумма содержимого: по ней следующая часть узнаёт, что её начальное состояние ещё то. */
    quint32 contentCrc() const { return m_contentCrc; }

    TimeUs checkpointUs() const { return m_checkpointUs; }
    TimeUs bucketUs() const { return m_bucketUs; }

    /* Сколько блоков части разобрано; меньше числа блоков - дальше порча. */
    int decodedBlocks() const { return m_decodedBlocks; }
    bool damaged() const { return m_damaged; }

    /* ---- Контрольные точки (нужен полный load) ---- */

    const QVector<PartCheckpoint> &checkpoints() const { return m_checkpoints; }

    /* Последняя контрольная точка со временем не позже partTimeUs (время части); 0, если раньше всех. */
    int checkpointAt(TimeUs partTimeUs) const;

    /*
     * Состояние контрольной точки - в реестр и конвейер (Registry::restoreState,
     * Ingest::restoreState). shiftUs прибавляется ко всем временам ПК: начало
     * части на оси того, кто читает (CapturePart::offsetUs; 0 - ось самой части).
     * Дальше разбор идёт с блока checkpoints()[checkpoint].block (feedPartBlocks),
     * у конвейера должно стоять начало оси (setOrigin). false - точки нет или
     * состояние не прочиталось; реестр тогда не трогается.
     */
    bool restore(int checkpoint, Registry *registry, Ingest *ingest, TimeUs shiftUs = 0,
                 QString *error = nullptr) const;

    /* ---- Устройства и сигналы на конец части (номера как в реестре после restore) ---- */

    int deviceCount() const { return m_devices.size(); }
    QString deviceName(int device) const;
    QString deviceOrigin(int device) const;
    int signalCount() const { return m_signals.size(); }
    QString signalPath(int signal) const;
    ValueKind signalKind(int signal) const;
    int signalDevice(int signal) const;
    int findSignal(const QString &path) const { return m_signalByPath.value(path, -1); }

    /* Описание сигнала на конец части (вид, разрядность, словарь, единица, масштаб). */
    SignalDesc signalDesc(int signal) const;

    /* Строка сигнала вида Text по номеру из сводки (SignalBucket::last); неизвестный номер - многоточие. */
    QString text(int signal, qint64 id) const;

    /*
     * Таблица строк сигнала вида Text на конец части (nullptr - не строковый).
     * У сцепленных частей таблица копится по всему архиву, номера строк не
     * меняются: таблица последней части цепочки годится для всех её частей.
     */
    std::shared_ptr<const TextTable> textTable(int signal) const;

    /* Значение сигнала на начало части (из предыдущей части); false - неизвестно. */
    bool initialValue(int signal, qint64 *value) const;

    /* ---- Сводка ---- */

    /* Интервалы сводки: номера от firstBucket() подряд, bucketCount() штук. */
    qint64 firstBucket() const { return m_firstBucket; }
    int bucketCount() const { return m_buckets.size(); }

    /*
     * Сигнал по интервалам, задевающим время части [fromUs, toUs): у каждого
     * интервала - смены, мин-макс и значение на конец (известное с начала части
     * или с первого отсчёта; интервалы без смен несут прежнее значение).
     */
    QVector<SignalBucket> signalBuckets(int signal, TimeUs fromUs = std::numeric_limits<TimeUs>::min(),
                                        TimeUs toUs = std::numeric_limits<TimeUs>::max()) const;

    /* Счётчики устройства по интервалам, задевающим [fromUs, toUs); интервалы без приёма - нули. */
    QVector<DeviceBucket> deviceBuckets(int device, TimeUs fromUs = std::numeric_limits<TimeUs>::min(),
                                        TimeUs toUs = std::numeric_limits<TimeUs>::max()) const;

    /* Сегменты приёма устройства за часть (время части): интервалы приёма, сдвиги, эпохи. */
    QVector<ClockSegment> deviceSegments(int device) const;

    /* Перезапуски устройства за часть: время ПК части начала каждой новой эпохи. */
    QVector<TimeUs> deviceRestarts(int device) const;

private:
    struct DeviceName {
        QString name;
        QString origin;
    };

    struct GroupName {
        int device = -1;
        QString name;
    };

    struct SignalName {
        int group = -1;
        QString name;
        int desc = -1;
        int texts = -1;
    };

    struct Entry {
        int signal = 0;
        quint32 changes = 0;
        bool hasRange = false;
        qint64 min = 0;
        qint64 max = 0;
        qint64 last = 0;
    };

    struct DeviceEntry {
        int device = 0;
        DeviceBucket counts;
    };

    struct Bucket {
        QVector<Entry> entries;
        QVector<DeviceEntry> devices;
    };

    struct Blob {
        int offset = 0;
        int size = 0;
    };

    void clear();
    bool parseHeader(const QByteArray &data, int *size, QString *error);
    bool parsePayload(const QByteArray &raw);
    bool readState(int checkpoint, Registry::State *reg, Ingest::State *ing, QString *error) const;

    bool m_loaded = false;
    bool m_headerOnly = false;
    PartIdentity m_part;
    bool m_hasPredecessor = false;
    PartIdentity m_predecessor;
    quint32 m_predecessorCrc = 0;
    TimeUs m_predecessorDelta = 0;
    TimeUs m_checkpointUs = 0;
    TimeUs m_bucketUs = 0;
    int m_decodedBlocks = 0;
    bool m_damaged = false;
    quint32 m_contentCrc = 0;
    quint32 m_rawSize = 0;
    quint32 m_storedSize = 0;

    QVector<EnumDictPtr> m_dicts;
    QVector<SignalDesc> m_descs;
    QVector<QByteArray> m_schemas;
    QVector<std::shared_ptr<TextTable>> m_texts;
    QVector<DeviceName> m_devices;
    QVector<GroupName> m_groups;
    QVector<SignalName> m_signals;
    QHash<QString, int> m_signalByPath;
    QVector<PartCheckpoint> m_checkpoints;
    QVector<Blob> m_blobs;
    QByteArray m_states;
    qint64 m_firstBucket = 0;
    QVector<Bucket> m_buckets;
    QVector<QPair<bool, qint64>> m_initial; // значения на начало части
    QVector<QVector<ClockSegment>> m_segments;
};

/* Ход построения: сделано и всего (байт частей или блоков); false - прервать. */
using IndexProgress = std::function<bool(qint64 done, qint64 total)>;

/*
 * Строит индекс части path и пишет его в indexPath (пусто - PartIndex::pathFor).
 * predecessor - загруженный целиком индекс предыдущей части того же архива и
 * deltaUs - сдвиг начала этой части от её начала (как у planCaptureFiles):
 * начальное состояние - конец предыдущей части; nullptr - с нуля. Только для
 * UMREC2. Файл пишется целиком или не пишется. false и текст в error - часть не
 * открылась, не UMREC2, прервано (progress вернул false) или индекс не записался.
 */
bool buildPartIndex(const QString &path, const PartIndex *predecessor, TimeUs deltaUs,
                    const PartIndexOptions &options = PartIndexOptions(), const QString &indexPath = QString(),
                    const IndexProgress &progress = IndexProgress(), QString *error = nullptr);

/* Что сделал ensurePartIndexes. */
struct IndexReport {
    int valid = 0;   // индекс уже был и годится
    int built = 0;   // построен (заново)
    int skipped = 0; // не строится: UMREC1, часть ещё пишется, файл не открылся
    QStringList problems; // почему пропущены
};

/*
 * Индексы частей одного архива по порядку (как их разложил planCaptureFiles):
 * часть i продолжает часть i - 1 (начальное состояние - её конец), первая часть
 * берётся как есть (годится и индекс, сцепленный с частью, которой в списке
 * нет). Негодный индекс строится заново; если перестроена часть, перестраиваются
 * и сцепленные с ней следующие. Часть, которую индексировать нельзя
 * (IndexReport::skipped), разрывает цепочку: следующая начинается с нуля.
 * progress - по байтам всех частей. false и текст в error - прервано или индекс
 * не записался; уже построенные индексы остаются.
 */
bool ensurePartIndexes(const QVector<CapturePart> &parts, const PartIndexOptions &options = PartIndexOptions(),
                       const IndexProgress &progress = IndexProgress(), IndexReport *report = nullptr,
                       QString *error = nullptr);

/*
 * Индекс одной закрытой части. Предыдущая часть: previous, если задан (следующий
 * файл того же захвата, например Monitor::startArchive), иначе предыдущая часть
 * той же папки и приставки (archivePredecessor). Предыдущие части без годного
 * индекса индексируются раньше - от самой ранней нужной.
 */
bool ensurePartIndex(const QString &path, const QString &previous = QString(),
                     const PartIndexOptions &options = PartIndexOptions(), const IndexProgress &progress = IndexProgress(),
                     IndexReport *report = nullptr, QString *error = nullptr);

/* Предыдущая по времени часть того же архива (имя по образцу папки архива, та же папка и приставка) или пусто. */
QString archivePredecessor(const QString &path);

/*
 * Прогоняет блоки части через конвейер, начиная с fromBlock (после
 * PartIndex::restore или продолжая разбор предыдущей части тем же конвейером).
 * Время датаграмм - на оси захвата с началом baseMonoUs (partTimeOnAxis); у
 * конвейера должно стоять setOrigin(baseMonoUs). Останавливается перед блоком,
 * начатым позже untilUs (по той же оси, от baseMonoUs), или на испорченном блоке;
 * где остановился - в *nextBlock. false и текст в error - часть не открылась.
 */
bool feedPartBlocks(const CapturePart &part, TimeUs baseMonoUs, int fromBlock, Ingest *ingest,
                    TimeUs untilUs = std::numeric_limits<TimeUs>::max(), int *nextBlock = nullptr,
                    QString *error = nullptr);

/*
 * Фоновое построение индексов: один поток с низким приоритетом на процесс и
 * очередь частей. Создаётся при первом обращении, останавливается вместе с
 * QCoreApplication (начатое построение прерывается, недостроенный индекс не
 * пишется). Части ставят в очередь те, кто их закрыл (ArchiveFolder::setIndexing).
 */
class PartIndexer : public QObject
{
    Q_OBJECT

public:
    static PartIndexer *instance();

    /* Поставить в очередь закрытую часть; previous - см. ensurePartIndex. Можно звать из любого потока. */
    void enqueue(const QString &path, const QString &previous = QString());

    /* Настройки следующих построений (тесты). Можно звать из любого потока. */
    void setOptions(const PartIndexOptions &options);

    /* Ждёт, пока очередь опустеет и построение кончится; true - успело за msecs. */
    bool waitIdle(int msecs);

signals:
    /* Индекс части построен или уже годился (ok) либо не построен (error). Испускается из потока индексов. */
    void indexed(const QString &path, bool ok, const QString &error);

private:
    friend class PartIndexerThread;

    PartIndexer();
    ~PartIndexer() override;

    static void destroyInstance();
    void work();

    struct Job {
        QString path;
        QString previous;
    };

    QThread *m_thread;
    QMutex m_mutex;
    QWaitCondition m_wake;
    QWaitCondition m_idle;
    QVector<Job> m_queue;
    PartIndexOptions m_options;
    bool m_busy = false;
    std::atomic<bool> m_stop{false};
};

} // namespace um
