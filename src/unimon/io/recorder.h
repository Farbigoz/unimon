#pragma once

/*
 * Запись сырого потока датаграмм в файл и чтение его обратно.
 *
 * Пишется то, что пришло от источников, до всякого разбора: описания полей идут
 * в самом потоке, поэтому файл самодостаточен и его можно заново прогнать через
 * конвейер приёма.
 *
 * Формат (little-endian):
 *   заголовок: 8 байт "UMREC1\r\n", i64 время начала записи (мс от 1970, UTC),
 *              i64 то же по монотонным часам ПК, мкс
 *   запись:    u32 длина остатка записи, i64 время приёма (монотонные часы, мкс),
 *              u32 адрес отправителя, u16 порт отправителя, u16 порт назначения,
 *              u16 длина имени источника, имя источника (UTF-8), нагрузка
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

namespace um {

class Ingest;
class Registry;

class Recorder : public QObject
{
    Q_OBJECT

public:
    explicit Recorder(QObject *parent = nullptr);

    bool isRecording() const { return m_file.isOpen(); }

    /* Сколько байт файла уже записано целыми записями; -1, если запись не идёт. */
    qint64 position() const { return m_file.isOpen() ? m_file.pos() : -1; }

public slots:
    /*
     * startMonoUs - начало записи по монотонным часам ПК: от него при чтении
     * отсчитывается время. Задаётся снаружи, чтобы совпадать с началом захвата.
     */
    void start(const QString &path, um::TimeUs startMonoUs);
    void stop();
    void write(const QVector<um::Datagram> &batch);

signals:
    /* error пуст, если всё в порядке. */
    void stateChanged(bool recording, const QString &path, const QString &error);

private:
    QFile m_file;
};

class RecordReader
{
public:
    bool open(const QString &path, QString *error = nullptr);

    /* false в конце файла или на обрыве записи; что из двух - говорит damaged(). */
    bool next(Datagram &out);

    /* То же, но из записи берётся только время приёма: для быстрого просмотра файла. */
    bool nextTime(TimeUs &pcUs);

    /* Чтение остановилось не на конце файла: хвост оборван или запись испорчена. */
    bool damaged() const { return m_damaged; }

    qint64 startWallMs() const { return m_startWallMs; }
    TimeUs startMonoUs() const { return m_startMonoUs; }

private:
    /* Следующая запись целиком, без длины; false - конец файла или обрыв (тогда m_damaged). */
    bool readRecord(QByteArray &record);

    QFile m_file;
    qint64 m_startWallMs = 0;
    TimeUs m_startMonoUs = 0;
    bool m_damaged = false;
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
 * последней датаграммы каждого файла (чтобы найти перекрытие). false и текст в
 * error, если файл не открылся, это не захват или файлы так не складываются.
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
 * Пишет захват из нескольких файлов одним файлом: заголовок первого файла,
 * дальше записи всех файлов по порядку со временем приёма на общей оси
 * (partTimeOnAxis). Открытый из такого файла захват совпадает с открытым из
 * частей. Файл пишется целиком или не пишется.
 */
bool writeMergedCapture(const QVector<CapturePart> &parts, const QString &path, QString *error = nullptr);

} // namespace um
