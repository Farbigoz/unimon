#pragma once

/*
 * Запись сырого потока датаграмм в файл и чтение его обратно.
 *
 * Пишется то, что пришло от источников, до всякого разбора: описания полей идут
 * в самом потоке, поэтому файл самодостаточен и его можно заново прогнать через
 * конвейер приёма.
 *
 * Запись (одинакова в обоих форматах, little-endian):
 *   u32 длина остатка записи, i64 время приёма (монотонные часы, мкс),
 *   u32 адрес отправителя, u16 порт отправителя, u16 порт назначения,
 *   u16 длина имени источника, имя источника (UTF-8), нагрузка
 *
 * Формат UMREC2 (пишется сейчас, little-endian). Записи идут блоками, каждый блок
 * сжат отдельно; при аварии теряется не больше начатого блока:
 *   заголовок файла, 32 байта:
 *              8 байт "UMREC2\r\n", i64 время начала записи (мс от 1970, UTC),
 *              i64 то же по монотонным часам ПК, мкс, u16 сжатие (RecordCodec:
 *              0 - без сжатия, 1 - zlib, остальные зарезервированы, например под
 *              zstd), u16 флаги (пока 0), u32 запас (0)
 *   блок:      заголовок 40 байт: 4 байта "UMBK", u32 длина данных блока в файле,
 *              u32 длина записей до сжатия, u32 число записей (не меньше одной),
 *              i64 наименьшее и i64 наибольшее время приёма записей блока (мкс),
 *              u32 CRC32 данных блока, u32 CRC32 первых 36 байт заголовка;
 *              дальше данные: записи подряд, сжатые по коду из заголовка файла
 *              (zlib - поток RFC 1950, уровень 1; без сжатия - как есть)
 *   оглавление (пишется при закрытии файла):
 *              4 байта "UMIX", u32 число блоков N, N раз по 36 байт: i64 место
 *              заголовка блока в файле, u32 длина данных, u32 длина записей,
 *              u32 число записей, i64 наименьшее и i64 наибольшее время; затем
 *              u32 CRC32 оглавления от "UMIX" до последнего элемента
 *   концовка (последние 16 байт файла):
 *              i64 место оглавления в файле, 8 байт "UMRECEND"
 *   CRC32 - обычная (zlib, многочлен 0xEDB88320).
 *
 * Блок закрывается, когда в нём набралась секунда данных по времени приёма или
 * 256 КБ записей, - что раньше, - а также по таймеру через секунду после первой
 * записи блока, даже если данных больше нет, и при закрытии файла. Закрытый блок
 * сразу сбрасывается на диск.
 *
 * Читатель находит оглавление по концовке. У файла без целого оглавления (запись
 * оборвалась аварией) оглавление восстанавливается проходом по заголовкам блоков,
 * без распаковки. Файл, оборванный ровно на границе блока, читается целиком и
 * испорченным не считается; блок с неверной контрольной суммой, оборванный блок
 * или мусор после блоков кончают читаемую часть - файл испорчен (damaged).
 *
 * Формат UMREC1 (писался до UMREC2, читается как раньше):
 *   заголовок: 8 байт "UMREC1\r\n", i64 время начала записи (мс от 1970, UTC),
 *              i64 то же по монотонным часам ПК, мкс
 *   дальше записи подряд, без блоков и сжатия.
 *
 * В начале файла могут стоять записи с именем источника "<schema>" (см.
 * knownSchemaSource): схемы устройств, известные программе до начала захвата.
 * Устройство рассылает схему редко, и без них начало файла не разобралось бы.
 *
 * Несколько последовательных файлов (архив, нарезанный по времени) читаются как
 * один захват: planCaptureFiles, loadCaptureParts, writeMergedCapture ниже.
 */

#include "unimon/core/datagram.h"

#include <QFile>
#include <QObject>
#include <QStringList>

class QIODevice;
class QTimer;

namespace um {

class Ingest;
class Registry;

/* Сжатие блоков UMREC2: код в заголовке файла. */
enum class RecordCodec : quint16 {
    None = 0,
    Zlib = 1,
    /* 2 и дальше - зарезервированы (zstd) */
};

/* Пределы блока UMREC2, см. описание формата. */
constexpr int kBlockRawBytes = 256 * 1024;
constexpr TimeUs kBlockSpanUs = 1000000;
constexpr int kBlockFlushMs = 1000;
constexpr int kBlockHeaderSize = 40;

/* Блок файла UMREC2: где лежит и что в нём, без распаковки. */
struct RecordBlock {
    qint64 offset = 0;       // место заголовка блока в файле
    quint32 storedBytes = 0; // длина данных блока в файле
    quint32 rawBytes = 0;    // длина записей до сжатия
    quint32 records = 0;
    TimeUs firstUs = 0;      // наименьшее время приёма записей блока, монотонные часы ПК
    TimeUs lastUs = 0;       // наибольшее

    /* Место сразу за блоком: там начинается следующий блок или оглавление. */
    qint64 end() const { return offset + kBlockHeaderSize + storedBytes; }
};

/* Заголовок файла захвата. */
struct RecordHeader {
    int version = 0;          // 1 - UMREC1, 2 - UMREC2
    qint64 startWallMs = 0;   // начало записи по календарю ПК, мс от 1970 (UTC)
    TimeUs startMonoUs = 0;   // то же по монотонным часам записавшего процесса
    RecordCodec codec = RecordCodec::None;
};

/*
 * Записанная часть файла, который ещё пишется: до конца последнего целого блока
 * и оглавление этих блоков. По ним идущий файл копируется в целый (recordTrailer).
 */
struct RecordedPrefix {
    qint64 bytes = -1; // -1 - запись не идёт
    QVector<RecordBlock> blocks;
};

/*
 * Оглавление и концовка UMREC2 для блоков blocks, если оглавление встанет в файле
 * на место indexOffset (сразу за последним блоком). Файл из начала идущего файла
 * длиной indexOffset и этого хвоста - целый файл UMREC2.
 */
QByteArray recordTrailer(const QVector<RecordBlock> &blocks, qint64 indexOffset);

/* CRC32 как в файле захвата (zlib, многочлен 0xEDB88320); нужна и индексу части. */
quint32 recordCrc32(const char *data, qint64 size);

/*
 * Запись UMREC2 в открытое устройство: заголовок, блоки, оглавление. Без потоков
 * и таймеров - блоки закрываются по объёму и по времени приёма записей; закрыть
 * начатый блок раньше можно closeBlock(). Сбрасывать устройство на диск - дело
 * того, кто пишет.
 */
class RecordWriter
{
public:
    /* Пишет заголовок файла с текущего места устройства. false - устройство не записало. */
    bool begin(QIODevice *device, qint64 startWallMs, TimeUs startMonoUs, RecordCodec codec = RecordCodec::Zlib);

    /* Запись в начатый блок; блок закрывается по пределам. false - устройство не записало блок. */
    bool append(const Datagram &d);

    /* Закрывает начатый блок, если он есть. */
    bool closeBlock();

    /* Закрывает начатый блок и пишет оглавление с концовкой. Дальше писать нельзя. */
    bool finish();

    /*
     * Меняет начало записи в заголовке (устройство должно уметь seek). Зовут,
     * пока в файл не легло ни одной датаграммы: см. ArchiveWriter.
     */
    bool setStart(qint64 startWallMs, TimeUs startMonoUs);

    bool hasPending() const { return m_pendingRecords > 0; }
    int pendingBytes() const { return m_raw.size(); }

    /* Конец последнего целого блока в файле. */
    qint64 position() const { return m_position; }

    const QVector<RecordBlock> &blocks() const { return m_blocks; }

    /* Сколько записей принято, вместе с начатым блоком. */
    quint64 records() const { return m_records; }

private:
    QIODevice *m_device = nullptr;
    RecordCodec m_codec = RecordCodec::Zlib;
    qint64 m_headerPos = 0;
    qint64 m_position = 0;
    QVector<RecordBlock> m_blocks;
    QByteArray m_raw;
    quint32 m_pendingRecords = 0;
    TimeUs m_pendingFirst = 0;
    TimeUs m_pendingLast = 0;
    quint64 m_records = 0;
};

class Recorder : public QObject
{
    Q_OBJECT

public:
    explicit Recorder(QObject *parent = nullptr);

    /* Файл закрывается как положено (с оглавлением), но без сигнала. */
    ~Recorder() override;

    bool isRecording() const { return m_file.isOpen(); }

    /* Сжатие следующих файлов; по умолчанию zlib. */
    void setCodec(RecordCodec codec) { m_codec = codec; }

    /*
     * Сколько байт файла уже записано целыми блоками; -1, если запись не идёт.
     * Начатый блок ещё в памяти.
     */
    qint64 position() const { return m_file.isOpen() ? m_writer.position() : -1; }

    /*
     * Объём файла с начатым блоком, который считается несжатым: оценка сверху для
     * пределов размера. -1, если запись не идёт.
     */
    qint64 size() const { return m_file.isOpen() ? m_writer.position() + m_writer.pendingBytes() : -1; }

    /* Записанная часть идущего файла; без записи - bytes == -1. */
    RecordedPrefix recorded() const;

    /* Сколько записей в текущем файле, вместе с начатым блоком. */
    quint64 records() const { return m_file.isOpen() ? m_writer.records() : 0; }

    /* Начало текущего файла по календарю, как в его заголовке. */
    qint64 startWallMs() const { return m_startWallMs; }

    /*
     * Новое начало текущего файла в заголовке. Только пока в файл ничего не
     * записано; false - поздно или не записалось.
     */
    bool setStart(qint64 startWallMs, TimeUs startMonoUs);

public slots:
    /*
     * startMonoUs - начало записи по монотонным часам ПК: от него при чтении
     * отсчитывается время. Задаётся снаружи, чтобы совпадать с началом захвата.
     */
    void start(const QString &path, um::TimeUs startMonoUs);
    void stop();
    void write(const QVector<um::Datagram> &batch);

    /* Закрывает начатый блок сейчас: всё принятое - на диске целыми блоками. */
    void closeBlock();

signals:
    /* error пуст, если всё в порядке. */
    void stateChanged(bool recording, const QString &path, const QString &error);

private:
    /* Закрыть файл с оглавлением; текст ошибки, если что-то не записалось. */
    QString finishFile();

    /* После записи блоков: сбросить на диск, перезапустить таймер; false - запись оборвана. */
    bool afterWrite(bool ok, int blocksBefore);
    void fail();

    QFile m_file;
    RecordWriter m_writer;
    RecordCodec m_codec = RecordCodec::Zlib;
    qint64 m_startWallMs = 0;
    QTimer *m_flushTimer;
};

class RecordReader
{
public:
    bool open(const QString &path, QString *error = nullptr);

    /* Только заголовок файла, без оглавления: быстро, для списка частей. */
    static bool readHeader(const QString &path, RecordHeader *header, QString *error = nullptr);

    /* false в конце файла или на обрыве записи; что из двух - говорит damaged(). */
    bool next(Datagram &out);

    /* То же, но из записи берётся только время приёма: для быстрого просмотра файла. */
    bool nextTime(TimeUs &pcUs);

    /* Чтение остановилось не на конце файла: хвост оборван или запись испорчена. */
    bool damaged() const { return m_damaged; }

    const RecordHeader &header() const { return m_header; }
    int version() const { return m_header.version; }
    qint64 startWallMs() const { return m_header.startWallMs; }
    TimeUs startMonoUs() const { return m_header.startMonoUs; }

    /* ---- Блоки UMREC2. У UMREC1 блоков нет: blocks() пуст. ---- */

    /*
     * Блоки файла по порядку: из оглавления или, если его нет, найденные проходом
     * по заголовкам. Время блоков - монотонные часы ПК, как у записей.
     */
    const QVector<RecordBlock> &blocks() const { return m_blocks; }

    /* Оглавление прочитано из концовки: файл закрыт как положено. */
    bool hasIndex() const { return m_hasIndex; }

    /* За последним найденным блоком мусор или обрывок: файл оборван не по границе блока. */
    bool tailDamaged() const { return m_tailDamaged; }

    /*
     * Записи блока index целиком (out заменяется). false - блок испорчен:
     * контрольная сумма, распаковка или записи не сходятся. Последовательное
     * чтение после этого продолжается с блока index + 1.
     */
    bool readBlock(int index, QVector<Datagram> *out);

    /* Следующий next() начнётся с первой записи блока index (index == blocks().size() - конец). */
    bool seekBlock(int index);

private:
    /* Следующая запись целиком, без длины; false - конец файла или обрыв (тогда m_damaged). */
    bool readRecord(const char *&data, int &size);

    /* UMREC2: загрузить блок в буфер; false - блок испорчен. */
    bool loadBlock(int index);

    /* Чтение упёрлось в порчу: дальше next() не читает; всегда false. */
    bool fail();

    /* UMREC2: оглавление из концовки или проходом по заголовкам. */
    void readIndex();
    bool readTrailer(qint64 fileSize);

    QFile m_file;
    RecordHeader m_header;
    bool m_damaged = false;
    bool m_broken = false; // последовательное чтение остановлено порчей

    QVector<RecordBlock> m_blocks;
    bool m_hasIndex = false;
    bool m_tailDamaged = false;
    int m_nextBlock = 0;   // какой блок грузить следующим
    QByteArray m_buffer;   // UMREC1: текущая запись; UMREC2: записи текущего блока
    int m_bufferPos = 0;
};

/*
 * Файл захвата как часть общего захвата. Захват можно открыть из нескольких
 * последовательных файлов: архив, нарезанный по времени (Monitor::startArchive
 * закрывает один файл и начинает следующий), или захваты, сохранённые один за
 * другим. Файлы встают на общую ось по времени начала записи; промежуток между
 * ними - время без данных.
 */
struct CapturePart {
    QString path;
    qint64 startWallMs = 0; // начало записи по календарю ПК, мс от 1970 (UTC)
    TimeUs startMonoUs = 0; // то же по монотонным часам записавшего процесса
    TimeUs offsetUs = 0;    // начало файла на общей оси: мкс от начала первого файла
    TimeUs durationUs = 0;  // от начала файла до последней датаграммы
    quint64 datagrams = 0;
    bool damaged = false;   // файл оборван или испорчен: прочитано до места порчи

    TimeUs endUs() const { return offsetUs + durationUs; }
};

/* Что известно о прочитанном захвате. */
struct CaptureFileInfo {
    qint64 startWallMs = 0; // начало записи первого файла по календарю ПК, мс от 1970 (UTC)
    TimeUs durationUs = 0;  // от начала первого файла до последней датаграммы
    quint64 datagrams = 0;
    bool damaged = false;   // хотя бы один файл оборван или испорчен
    QVector<CapturePart> parts; // файлы по времени; у захвата из одного файла - один
};

/*
 * Раскладывает файлы захвата на общую ось, ничего не разбирая:
 *   - файлы идут по времени начала записи (по календарю ПК);
 *   - сдвиг следующего файла от предыдущего - разница начал по монотонным часам,
 *     если она сходится с разницей по календарю (с точностью до
 *     kSameClockToleranceUs): тогда оба файла писал один процесс и сдвиг точный.
 *     Монотонные часы считаются от запуска процесса, поэтому у файлов разных
 *     процессов разницы сходятся, только если процессы запущены почти разом;
 *     допуск взят заметно меньше порога, при котором DeviceClock видит
 *     перезапуск, так что и такое совпадение перезапуска не изобразит.
 *     Иначе - разница по календарю, с точностью до миллисекунды;
 *   - файл, начатый раньше, чем кончился предыдущий (больше чем на
 *     kOverlapToleranceUs), - ошибка: захваты не последовательные;
 *   - повтор файла в списке - ошибка.
 * Для одного файла читается только заголовок; для нескольких - ещё и время
 * последней датаграммы каждого файла (чтобы найти перекрытие): у UMREC2 - из
 * оглавления блоков, у UMREC1 - просмотром записей. false и текст в error, если
 * файл не открылся, это не захват или файлы так не складываются.
 */
bool planCaptureFiles(const QStringList &paths, QVector<CapturePart> *parts, QString *error = nullptr);

/* Допуски раскладки, см. planCaptureFiles. */
constexpr TimeUs kSameClockToleranceUs = 250000;
constexpr TimeUs kOverlapToleranceUs = 1000000;

/*
 * Время приёма датаграммы файла part на общей монотонной оси захвата, начало
 * которой - начало первого файла (baseMonoUs - его startMonoUs). У первого файла
 * время не меняется.
 */
inline TimeUs partTimeOnAxis(const CapturePart &part, const TimeUs baseMonoUs, const TimeUs pcUs)
{
    return baseMonoUs + part.offsetUs + (pcUs - part.startMonoUs);
}

/*
 * Прогоняет файлы захвата, разложенные planCaptureFiles, через один конвейер
 * приёма, по порядку: реестр и конвейер сбрасываются, время в реестре идёт от
 * начала первого файла, часы реестра встают на последней датаграмме. Поэтому
 * схемы и часы устройств переходят из файла в файл. Оборванный файл читается
 * до места порчи, дальше идёт следующий (CapturePart::damaged). false и текст в
 * error, если первый файл не открылся; реестр тогда не трогается. Файл после
 * первого, который не открылся, считается испорченным с нулём датаграмм.
 */
bool loadCaptureParts(const QVector<CapturePart> &parts, Registry *registry, Ingest *ingest,
                      CaptureFileInfo *info = nullptr, QString *error = nullptr);

/* planCaptureFiles и loadCaptureParts вместе. */
bool loadCaptureFiles(const QStringList &paths, Registry *registry, Ingest *ingest, CaptureFileInfo *info = nullptr,
                      QString *error = nullptr);

/*
 * Прогоняет файл захвата через конвейер приёма: то же, что loadCaptureFiles из
 * одного файла. false и текст в error, если файл не открылся или это не захват;
 * реестр тогда не трогается.
 */
bool loadCaptureFile(const QString &path, Registry *registry, Ingest *ingest, CaptureFileInfo *info = nullptr,
                     QString *error = nullptr);

/*
 * Замечание об оборванных файлах захвата из нескольких файлов, по файлу на
 * каждый: "файл b.umrec оборван или испорчен, показано то, что прочиталось:
 * 120 датаграмм". Пусто, если все файлы целы.
 */
QString damagedPartsNote(const QVector<CapturePart> &parts);

/*
 * Пишет захват из нескольких файлов одним файлом UMREC2: начало записи первого
 * файла, дальше записи всех файлов по порядку со временем приёма на общей оси
 * (partTimeOnAxis). Открытый из такого файла захват совпадает с открытым из
 * частей. Файл пишется целиком или не пишется. Из одного файла - перевод в
 * UMREC2 (umrec_convert): время записей не меняется.
 */
bool writeMergedCapture(const QVector<CapturePart> &parts, const QString &path, QString *error = nullptr,
                        RecordCodec codec = RecordCodec::Zlib);

} // namespace um
