#pragma once

/*
 * Чтение архива по участкам: общий слой для Player, агента и unimon. Архив -
 * последовательные части (папка архива или список файлов, разложенные
 * planCaptureFiles на одну ось), у частей - индексы .umidx (io/partindex.h).
 *
 * Открытие (ArchiveReader::open) проверяет и при надобности строит индексы
 * (ensurePartIndexes, с ходом и отменой) и читает их, не разбирая данных:
 *
 *   - весь период на оси архива (мкс от начала первой части, время ПК): части,
 *     промежутки между ними, у устройств - интервалы приёма и перезапуски
 *     (сегменты частей, сложенные на одну ось), счётчики пакетов за весь
 *     архив; метки и описание из файлов меток частей (PartMarks);
 *   - устройства и сигналы архива: пути, описание (вид, единица, словарь),
 *     таблицы строк;
 *   - сводку за любой период (signalSummary, deviceSummary) - по интервалам
 *     сводки индексов, без разбора данных.
 *
 * Подробный участок (loadWindow) - реестр с данными участка [from, to):
 * восстанавливается контрольная точка не позже from - kWindowMarginUs (точки
 * идут раз в минуту, лишнего разбирается не больше минуты), дальше блоки
 * разбираются до to + kWindowMarginUs, через стыки частей - тем же конвейером,
 * как при разборе архива с начала. Запас с обеих сторон - на датаграммы
 * разных источников, легшие в соседние блоки не по порядку времени. Если на
 * to ещё придержаны сообщения со временем раньше to (ждут схему), разбор идёт
 * дальше, пока они не разберутся, но не дальше kHeldLookaheadUs за to.
 *
 * В реестре участка у каждого сигнала - значение, действовавшее на from
 * (последний отсчёт раньше from), и все отсчёты с from до to; более ранняя
 * история не хранится, поэтому память - по участку, а не по архиву. Отсчёты
 * после to (до места, где разбор остановился) тоже остаются, но они могут быть
 * неполными. Для [from, to) участок совпадает с разбором всего архива с начала
 * (loadCaptureParts): те же отсчёты с теми же метками времени и поколениями,
 * то же значение на from. Отступления (ArchiveWindow::exact() == false и
 * замечание note()):
 *   - часть с индексом, цепочка которого прервана раньше (часть без индекса
 *     между ними), начинается с нуля, как открытая отдельно: значения из
 *     прежних частей на ней не известны;
 *   - первая часть списка, индекс которой сцеплен с частью вне списка, знает
 *     значения из той части (полный разбор списка их не знает) - это
 *     отступлением не считается.
 * Части без индекса (UMREC1, ещё пишущаяся часть, индекс не построился)
 * разбираются с конца ближайшей предыдущей части с индексом (или с начала
 * архива), UMREC1 - целиком. Испорченная часть читается до места порчи, дальше
 * идёт следующая, как в loadCaptureParts.
 *
 * Время сводки и участка - время приёма (ПК). Интервалы сводки на оси архива:
 * [k * разрешение, (k + 1) * разрешение), разрешение - кратное интервалу
 * индекса (60 с). Интервалы индекса отсчитаны от начала своей части; на ось
 * архива каждый ложится целиком в тот интервал сводки, куда попадает его
 * середина (с точностью до половины интервала индекса). Значение на конец
 * интервала сводки - последнее по порядку разбора среди легших в этот или
 * более ранние интервалы. Подробно - signalSummary.
 *
 * Потоки: после open читатель только читает, его константные методы можно звать
 * из нескольких потоков сразу (загруженные индексы - в общем кэше под замком).
 * Участок, загруженный в другом потоке, передаётся через
 * ArchiveWindow::moveToThread или ArchiveWindowLoader (фон, отмена, ход).
 */

#include "unimon/core/csvexport.h"
#include "unimon/core/marks.h"
#include "unimon/io/partindex.h"

#include <QObject>
#include <QStringList>
#include <QVector>

#include <memory>
#include <vector>

class QThread;

namespace um {

constexpr TimeUs kWindowMarginUs = 2000000;    // запас участка до from и после to
constexpr TimeUs kHeldLookaheadUs = 600000000; // сколько разбирать за to ради придержанных сообщений
constexpr TimeUs kArchiveGapUs = 1000000;      // промежуток между частями короче этого - стык, а не промежуток

struct ArchiveOptions {
    PartIndexOptions index;

    /* Строить недостающие и негодные индексы при открытии; false - только годные, остальные части - без индекса. */
    bool buildIndexes = true;

    /*
     * Сводка всего архива держится в памяти по интервалам такой длины (кратной
     * интервалу индекса), чтобы на весь период их было не больше overviewBuckets.
     * Запросы с разрешением, кратным ей, отвечаются из памяти; остальные читают
     * индексы нужных частей.
     */
    int overviewBuckets = 2048;

    /* Сколько индексов частей держать загруженными целиком (контрольные точки, подробная сводка). */
    int cachedIndexes = 8;
};

/* Часть архива. */
struct ArchivePart {
    CapturePart capture; // путь, начало, место на оси архива, длительность, испорчена ли
    bool indexed = false; // индекс годен и прочитан
    bool chained = false; // начальное состояние индекса - конец предыдущей части списка
    bool exact = false;   // состояние контрольных точек - как при разборе архива с начала
    QString problem;      // почему без индекса

    TimeUs startUs() const { return capture.offsetUs; }
    TimeUs endUs() const { return capture.endUs(); }
};

/*
 * Промежуток между частями: время без записи, от последних данных части до начала
 * следующей, если оно не короче kArchiveGapUs (на стыке частей одной записи между
 * последней датаграммой части и началом следующей - доли секунды).
 */
struct ArchiveGap {
    TimeUs startUs = 0;
    TimeUs endUs = 0;
};

/* Устройство архива за весь период (по индексам частей). */
struct ArchiveDevice {
    QString name;
    QString origin;
    QVector<ClockSegment> segments; // интервалы приёма на оси архива
    QVector<TimeUs> restarts;       // моменты перезапуска на оси архива
    quint64 packets = 0;            // счётчики за весь архив
    quint64 lostPackets = 0;
    quint64 duplicates = 0;
    quint64 undecoded = 0;
};

/* Сигнал за интервал сводки архива. */
struct SignalSummary {
    TimeUs startUs = 0;   // интервал на оси архива: [startUs, endUs)
    TimeUs endUs = 0;
    bool covered = false; // в интервал легла хотя бы одна минута части с индексом (иначе - промежуток или часть без индекса)
    bool known = false;   // значение на конец интервала известно
    quint32 changes = 0;  // смены значения (сохранённые отсчёты)
    bool hasRange = false; // min и max есть: были смены, сигнал не строковый
    qint64 min = 0;       // наименьший и наибольший сохранённый ключ смен интервала (см. value.h);
    qint64 max = 0;       // значение на начало интервала - last предыдущего
    qint64 last = 0;      // значение на конец интервала
    QString lastText;     // у строк - строка last
};

/* Устройство за интервал сводки архива. */
struct DeviceSummary {
    TimeUs startUs = 0;
    TimeUs endUs = 0;
    bool covered = false;
    quint64 packets = 0;
    quint64 lostPackets = 0;
    quint64 duplicates = 0;
    quint64 undecoded = 0;
};

class ArchiveReader;

/*
 * Подробный участок архива: свой реестр с данными участка (см. ArchiveReader).
 * Объекты реестра и конвейера живут в потоке, где участок загружен; передать
 * в другой поток - moveToThread из потока загрузки (ArchiveWindowLoader делает
 * это сам).
 */
class ArchiveWindow
{
public:
    ArchiveWindow();
    ~ArchiveWindow();
    ArchiveWindow(const ArchiveWindow &) = delete;
    ArchiveWindow &operator=(const ArchiveWindow &) = delete;

    /* Участок на оси архива, за который данные точны: [fromUs, toUs). */
    TimeUs fromUs() const { return m_from; }
    TimeUs toUs() const { return m_to; }

    /* С какого момента архива начат разбор (контрольная точка, конец части или начало архива). */
    TimeUs decodeStartUs() const { return m_decodeStart; }

    /* Где разбор остановился: всё, что раньше, разобрано (время блока, на котором встал). */
    TimeUs decodedToUs() const { return m_decodedTo; }

    /* Разбор дошёл до конца архива. */
    bool atEnd() const { return m_part < 0; }

    /* Состояние на начале разбора - как при разборе архива с начала (см. ArchiveReader). */
    bool exact() const { return m_exact; }

    /* Замечание: с чего пришлось начать разбор, испорченные части; пусто - всё как положено. */
    QString note() const { return m_note; }

    Registry &registry() { return *m_registry; }
    const Registry &registry() const { return *m_registry; }

    /* Сколько разобрано: блоков и байт записей (до сжатия). */
    int decodedBlocks() const { return m_blocks; }
    qint64 decodedBytes() const { return m_bytes; }

    /* Переносит реестр и конвейер участка в поток thread; звать из потока, где участок сейчас. */
    void moveToThread(QThread *thread);

private:
    friend class ArchiveReader;

    std::unique_ptr<Registry> m_registry;
    std::unique_ptr<Ingest> m_ingest;
    TimeUs m_from = 0;
    TimeUs m_to = 0;
    TimeUs m_decodeStart = 0;
    TimeUs m_decodedTo = 0;
    int m_part = 0;  // с какой части и блока продолжать разбор; m_part < 0 - конец архива
    int m_block = 0;
    bool m_exact = true;
    QString m_note;
    int m_blocks = 0;
    qint64 m_bytes = 0;
};

class ArchiveReader
{
public:
    ArchiveReader();
    ~ArchiveReader();
    ArchiveReader(const ArchiveReader &) = delete;
    ArchiveReader &operator=(const ArchiveReader &) = delete;

    /*
     * Открывает архив из последовательных файлов (порядок не важен, правила -
     * planCaptureFiles). progress - ход построения и чтения индексов, false -
     * прервать. false и текст в error - файлы не складываются, первый не
     * открылся или прервано; открытый раньше архив тогда остаётся.
     */
    bool open(const QStringList &paths, const ArchiveOptions &options = ArchiveOptions(),
              const IndexProgress &progress = IndexProgress(), QString *error = nullptr);

    /* Все части папки архива с приставкой prefix (пусто - с любой, см. archiveParts). */
    bool openFolder(const QString &folder, const QString &prefix = QString(), const ArchiveOptions &options = ArchiveOptions(),
                    const IndexProgress &progress = IndexProgress(), QString *error = nullptr);

    void close();
    bool isOpen() const { return !m_parts.isEmpty(); }

    const ArchiveOptions &options() const { return m_options; }

    /* ---- Весь период ---- */

    const QVector<ArchivePart> &parts() const { return m_parts; }
    QStringList files() const;
    QVector<ArchiveGap> gaps() const;

    /* Ноль оси по календарю ПК (начало первой части), мс от 1970 (UTC). */
    qint64 startWallMs() const { return m_parts.isEmpty() ? 0 : m_parts.first().capture.startWallMs; }

    /* От начала первой части до последних данных. */
    TimeUs durationUs() const { return m_duration; }

    /* Номер части, в которой лежит момент t (последняя, начатая не позже t); -1 - раньше первой. */
    int partAt(TimeUs t) const;

    /* Что сделано с индексами при открытии. */
    const IndexReport &indexReport() const { return m_report; }

    /* Замечание к архиву: испорченные части, части без индекса; пусто - всё в порядке. */
    QString note() const { return m_note; }

    /* Замечание о файлах меток частей, которые не прочитались; пусто - всё прочитано. */
    QString marksNote() const { return m_marksNote; }

    /* Метки частей на оси архива и описание (только чтение; вести метки - PartMarks у того, кто открыл архив). */
    QVector<Mark> marks() const { return m_marks.marks(); }
    QString captureNote() const { return m_marks.note(); }

    /* ---- Устройства и сигналы (номера - свои у читателя, не реестра) ---- */

    int deviceCount() const { return static_cast<int>(m_devices.size()); }
    const ArchiveDevice &device(int device) const { return m_devices[static_cast<size_t>(device)]; }
    int findDevice(const QString &name) const;

    /*
     * Сигналы по порядку появления в архиве. SignalInfo - с описанием на конец
     * архива и таблицей строк последней части; история пуста; group - -1,
     * устройство - signalDevice.
     */
    int signalCount() const { return static_cast<int>(m_signals.size()); }
    const SignalInfo &signal(int signal) const { return m_signals[static_cast<size_t>(signal)]; }
    int findSignal(const QString &path) const { return m_signalByPath.value(path, -1); }
    int signalDevice(int signal) const { return m_signalDevice.value(signal, -1); }

    /*
     * Наполняет реестр очертанием архива - для показа всего периода, когда
     * данные грузятся участками (unimon): реестр сбрасывается, в нём устройства
     * с интервалами приёма за весь архив и счётчиками пакетов, группы и сигналы
     * с описанием на конец архива. Интервалы приёма - по часам ПК (в режиме
     * "время устройства" те же), эпохи пронумерованы по порядку. У сигнала
     * вместо истории - значение на конец архива (один отсчёт в начале интервала
     * сводки, где сигнал менялся в последний раз) и число смен за архив. Часы
     * реестра встают на конце архива, начало по календарю - startWallMs().
     */
    void fillOutline(Registry *registry) const;

    /* ---- Сводка ---- */

    /* Интервал индексов (60 с) и интервал сводки в памяти (кратный ему). */
    TimeUs bucketUs() const { return m_options.index.bucketUs; }
    TimeUs overviewBucketUs() const { return m_coarseUs; }

    /*
     * Сигнал по интервалам [k * r, (k + 1) * r) оси архива, задевающим
     * [fromUs, toUs); r - resolutionUs, округлённое вверх до кратного bucketUs().
     * В интервал сводки ложатся интервалы индексов частей (минуты от начала своей
     * части), середина которых в него попадает: смены складываются, мин-макс
     * объединяются; значение на конец - последнее по порядку разбора (часть,
     * минута) среди легших в этот и более ранние интервалы, а также значений на
     * начало частей. Части без индекса в сводку не входят (covered).
     * Разрешение, кратное overviewBucketUs(), считается из памяти, иначе
     * читаются индексы частей, задевающих период.
     */
    QVector<SignalSummary> signalSummary(int signal, TimeUs fromUs, TimeUs toUs, TimeUs resolutionUs) const;

    /* Счётчики устройства по тем же интервалам. */
    QVector<DeviceSummary> deviceSummary(int device, TimeUs fromUs, TimeUs toUs, TimeUs resolutionUs) const;

    /*
     * Итог за период [fromUs, toUs), расширенный до интервалов индекса (минут на
     * оси архива): середина - из сводки в памяти, края - из индексов частей.
     * Годится для любого периода, хоть за месяцы.
     */
    SignalSummary signalTotal(int signal, TimeUs fromUs, TimeUs toUs) const;
    DeviceSummary deviceTotal(int device, TimeUs fromUs, TimeUs toUs) const;

    /* Интервалы сводки одним итогом: смены и счётчики сложены, мин-макс объединены, значение - на конец последнего. */
    static SignalSummary merge(const QVector<SignalSummary> &buckets);
    static DeviceSummary merge(const QVector<DeviceSummary> &buckets);

    /* ---- Подробный участок ---- */

    /*
     * Загружает участок [fromUs, toUs) (см. описание в начале файла). progress -
     * ход в байтах записей, false - прервать (можно из другого потока через
     * свой флаг). nullptr и текст в error - прервано или архив не открыт.
     */
    std::unique_ptr<ArchiveWindow> loadWindow(TimeUs fromUs, TimeUs toUs, QString *error = nullptr,
                                              const IndexProgress &progress = IndexProgress()) const;

    /*
     * Продолжает разбор участка до toUs (для воспроизведения) и выбрасывает
     * историю раньше keepFromUs (значение на keepFromUs остаётся): участок
     * становится [max(fromUs, keepFromUs), max(toUs, прежний)). false - прервано.
     */
    bool extendWindow(ArchiveWindow *window, TimeUs toUs, TimeUs keepFromUs, QString *error = nullptr,
                      const IndexProgress &progress = IndexProgress()) const;

    /*
     * Экспорт истории сигналов в CSV (core/csvexport.h) кусками по chunkUs: куски
     * разбираются по очереди (loadWindow с запасом kExportMarginUs), в памяти -
     * один кусок, а не весь архив. Файл тот же, что у экспорта архива,
     * разобранного целиком; сигнал, которого в куске ещё нет, - пустые ячейки.
     * Границы options.from и options.to - на оси архива; без границ - весь
     * архив. progress - (done, total) в микросекундах оси архива, false -
     * отменить. Файл пишется через QSaveFile: при ошибке и отмене его нет.
     */
    static constexpr TimeUs kExportMarginUs = 60000000;
    static constexpr TimeUs kExportChunkUs = 600000000;

    CsvExportResult exportCsv(const CsvExportOptions &options, const QString &path,
                              const CsvProgress &progress = CsvProgress(), TimeUs chunkUs = kExportChunkUs) const;

private:
    struct PartData;
    struct Coarse;
    struct Contribution;
    class IndexCache;

    bool openParts(const QVector<CapturePart> &plan, const ArchiveOptions &options, const IndexProgress &progress,
                   QString *error);
    std::shared_ptr<const PartIndex> index(int part, QString *error = nullptr) const;
    TimeUs resolution(TimeUs resolutionUs) const;
    void contributions(int part, const PartIndex &index, int signal, QVector<Contribution> *out) const;
    void deviceContributions(int part, const PartIndex &index, int device, QVector<Contribution> *out) const;
    QString textOf(int signal, int part, qint64 id) const;
    bool decode(ArchiveWindow *window, TimeUs toUs, TimeUs keepFromUs, const IndexProgress &progress,
                QString *error) const;

    /* Придержанные сообщения со временем раньше toUs всё ещё ждут в контрольной точке части на пределе ожидания. */
    bool heldPendingLater(int part, TimeUs fromUs, TimeUs toUs) const;

    ArchiveOptions m_options;
    QVector<ArchivePart> m_parts;
    std::vector<PartData> m_data;
    TimeUs m_duration = 0;
    TimeUs m_baseMono = 0;
    IndexReport m_report;
    QString m_note;
    QString m_marksNote;
    MarkStore m_marks;

    std::vector<ArchiveDevice> m_devices;
    QHash<QString, int> m_deviceByName;
    std::vector<SignalInfo> m_signals;
    QHash<QString, int> m_signalByPath;
    QHash<int, int> m_signalDevice;

    TimeUs m_coarseUs = 0;
    std::unique_ptr<Coarse> m_coarse;
    std::unique_ptr<IndexCache> m_cache;
};

/*
 * Загрузка участков в фоне: каждый запрос - в своём потоке, новый запрос
 * отменяет прежний (его итог отбрасывается). Готовый участок переносится в
 * поток загрузчика и забирается takeWindow() по сигналу finished. Объект живёт
 * в потоке, которому отдаёт участки (обычно поток интерфейса); при уничтожении
 * отменяет начатое и ждёт потоков.
 */
class ArchiveWindowLoader : public QObject
{
    Q_OBJECT

public:
    explicit ArchiveWindowLoader(std::shared_ptr<const ArchiveReader> reader, QObject *parent = nullptr);
    ~ArchiveWindowLoader() override;

    /* Начинает загрузку участка [fromUs, toUs); прежняя отменяется. Возвращает номер запроса. */
    quint64 load(TimeUs fromUs, TimeUs toUs);

    /* Отменяет начатую загрузку (finished придёт с ok == false). */
    void cancel();

    bool isLoading() const { return m_running > 0; }

    /* Готовый участок последнего запроса (после finished с ok); дальше - nullptr. */
    std::unique_ptr<ArchiveWindow> takeWindow();

    /* Ждёт окончания всех потоков загрузки (тесты); true - успели за msecs. */
    bool wait(int msecs);

signals:
    /* Ход загрузки запроса request: байт записей разобрано из примерно total. */
    void progress(quint64 request, qint64 done, qint64 total);

    /* Запрос request кончился: ok - участок готов (takeWindow), иначе error (отменён или не загрузился). */
    void finished(quint64 request, bool ok, const QString &error);

private:
    struct Job;

    void deliver(const std::shared_ptr<Job> &job);

    std::shared_ptr<const ArchiveReader> m_reader;
    quint64 m_next = 0;
    std::shared_ptr<Job> m_current;
    QVector<std::shared_ptr<Job>> m_jobs;
    std::unique_ptr<ArchiveWindow> m_ready;
    int m_running = 0;
};

} // namespace um
