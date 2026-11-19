#pragma once

/*
 * Запись архива: папка с частями и сторож свободного места. Общая часть захвата
 * unimon (Engine) и монитора для программы-хоста (Monitor).
 *
 * Пишет через ArchiveWriter (файл, схемы в начале, метки) и живёт в потоке
 * ввода-вывода рядом с ним: каждая пачка датаграмм идёт сюда (write), и смена
 * части происходит между двумя пачками - ни одна датаграмма не теряется и не
 * попадает в две части.
 *
 * Два режима.
 *
 * Одиночный файл (openFile): файл выбирает тот, кто зовёт (временный файл
 * захвата unimon, Monitor::startArchive). Здесь только сторож места: файл не
 * открывается и запись останавливается с ошибкой, когда на диске файла свободно
 * меньше минимума (setSpaceLimits).
 *
 * Папка архива (start, ArchiveFolderOptions): запись режется на части -
 * обычные самодостаточные захваты .umrec - с именами
 *   <приставка>_ГГГГ-ММ-ДД_чч-мм-сс.umrec
 * по местному времени начала части; если такой файл уже есть, к имени
 * добавляется _2, _3 и так далее. Новая часть начинается:
 *   - на границе периода по местным часам: часовая часть - в чч:00, 15-минутная -
 *     в чч:00, чч:15...; отсчёт идёт от местной полуночи, и полночь - всегда
 *     граница (период, не делящий сутки, у последней части суток короче). Первая
 *     часть кончается на ближайшей границе и обычно короче периода;
 *   - раньше, если часть доросла до maxPartBytes (проверяется после каждой пачки,
 *     поэтому часть может превысить предел на одну пачку).
 *
 * Свободное место на диске папки (файла) проверяется при открытии, при смене
 * части и раз в несколько секунд (setPollIntervalMs), но не на каждой пачке:
 *   - меньше warnFreeBytes - сигнал spaceLow, один раз; снова - только после
 *     того, как место освободилось до warnFreeBytes и опять кончается;
 *   - меньше minFreeBytes - в режиме Stop и у одиночного файла запись
 *     останавливается: stateChanged(false, файл, ошибка с объяснением). В режиме
 *     Ring сначала удаляются самые старые части, и только если удалять больше
 *     нечего, а места всё ещё мало, запись останавливается так же.
 *
 * Кольцо (ArchiveLimit::Ring) держит папку в пределах ringMaxBytes (все части
 * этой приставки вместе с текущей) и ringMaxDays (часть, законченная раньше,
 * чем столько суток назад, по времени изменения файла): при смене части и при
 * каждой проверке места удаляются самые старые части, пока предел не соблюдён.
 * Удаляется только то, что точно часть этого архива: файл в этой папке, имя
 * которого в точности по образцу этой приставки и у которого заголовок захвата
 * unimon. Чужие файлы, файлы других приставок и текущая часть не удаляются
 * никогда. Вместе с частью удаляется её файл меток (MarkStore::markFileFor).
 * Файл, который не удалился (например, открыт другой программой), остаётся;
 * удаляется следующий по старшинству.
 *
 * Описание архива (setNote) в режиме папки пишется в файл меток каждой новой
 * части: каждая часть самодостаточна и с описанием. Метки (ArchiveWriter::addMark)
 * пишутся в текущую часть.
 *
 * Индекс части (<часть>.umidx, см. unimon/io/partindex.h) при setIndexing
 * строится в фоне (PartIndexer), когда часть закрыта; кольцо удаляет его вместе
 * с частью.
 */

#include "unimon/core/datagram.h"

#include <QObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QVector>

#include <functional>

class QTimer;

namespace um {

class ArchiveWriter;

constexpr qint64 kGiB = 1024LL * 1024 * 1024;

enum class ArchiveLimit {
    Stop, // места меньше минимума - запись останавливается
    Ring, // удаляются самые старые части: по пределам кольца и когда места меньше минимума
};

struct ArchiveFolderOptions {
    QString folder;                         // создаётся, если его нет
    QString prefix = QStringLiteral("unimon"); // начало имён частей; без / \ : * ? " < > |
    int partSeconds = 3600;                 // период части, 1..86400 с; 0 - не резать по времени
    qint64 maxPartBytes = kGiB;             // предел части; 0 - не резать по размеру
    ArchiveLimit limit = ArchiveLimit::Stop;
    qint64 ringMaxBytes = 100 * kGiB;       // кольцо: все части вместе не больше; 0 - без предела
    int ringMaxDays = 0;                    // кольцо: части не старше стольких суток; 0 - без предела
    qint64 minFreeBytes = 2 * kGiB;         // свободного места на диске не меньше - всегда
    qint64 warnFreeBytes = 7 * kGiB;        // меньше - предупреждение (не меньше minFreeBytes)
};

/* Что сейчас с записью: для строки состояния. */
struct ArchiveStatus {
    bool recording = false;
    QString folder;            // папка архива; пусто - одиночный файл
    QString file;              // текущий файл (часть)
    qint64 fileStartMs = 0;    // начало текущей части по календарю, мс от 1970 (UTC)
    int parts = 0;             // частей этой приставки в папке, вместе с текущей
    qint64 totalBytes = 0;     // их общий объём
    qint64 freeBytes = -1;     // свободно на диске при последней проверке; -1 - неизвестно
    qint64 minFreeBytes = 0;   // на каком остатке запись остановится
    bool spaceLow = false;     // свободно меньше порога предупреждения
};

class ArchiveFolder : public QObject
{
    Q_OBJECT

public:
    /* writer - запись, через которую пишутся файлы; живёт в том же потоке и дольше этого объекта. */
    explicit ArchiveFolder(ArchiveWriter *writer, QObject *parent = nullptr);

    /*
     * Начинает запись в папку: закрывает текущий файл (если есть), проверяет
     * настройки, создаёт папку, применяет пределы кольца, проверяет место и
     * открывает первую часть. Начало части - nowMono по монотонным часам ПК.
     * false и текст в error, если записать нельзя; запись тогда не идёт.
     */
    bool start(const ArchiveFolderOptions &options, TimeUs nowMono, QString *error = nullptr);

    /*
     * Одиночный файл со сторожем места: закрывает текущий файл (и папку) и
     * начинает path. false и текст в error, если файл не открылся или на его диске
     * меньше минимума.
     */
    bool openFile(const QString &path, TimeUs nowMono, QString *error = nullptr);

    /* Закрывает текущий файл; запись в папку прекращается. */
    void close();

    /* Пределы места для одиночного файла (у папки они в ArchiveFolderOptions). По умолчанию 2 и 7 ГБ. */
    void setSpaceLimits(qint64 minFreeBytes, qint64 warnFreeBytes);

    /* Описание архива: пишется в текущую часть и в каждую следующую (одиночный файл - только в текущий). */
    bool setNote(const QString &note, QString *error = nullptr);

    /*
     * Строить ли в фоне (PartIndexer) индексы закрытых частей папки (parts) и
     * закрытых одиночных файлов (files; следующий одиночный файл продолжает
     * предыдущий - как в Monitor::startArchive). По умолчанию - нет.
     */
    void setIndexing(bool parts, bool files);

    bool isFolder() const { return m_folderMode; }
    ArchiveFolderOptions options() const { return m_options; }
    ArchiveStatus status() const;

    /* Части архива в папке по времени, вместе с текущей. Пусто, если запись не в папку. */
    QStringList parts() const;

    /* Пачка датаграмм: смена части, если пора, затем запись. Без файла пачка никуда не пишется. */
    void write(const QVector<um::Datagram> &batch);

    /*
     * Проверка по таймеру: граница периода, свободное место, пределы кольца.
     * Таймер зовёт её сам; тесты - напрямую.
     */
    void poll();

    /* ---- Для тестов ---- */

    /* Календарь, мс от 1970 (UTC): по нему режутся части и считается возраст. По умолчанию - часы ПК. */
    void setClock(std::function<qint64()> clock);

    /* Свободное место на диске каталога, байт; -1 - неизвестно. По умолчанию - QStorageInfo. */
    void setFreeSpaceQuery(std::function<qint64(const QString &dir)> query);

    /* Как часто poll(); 0 - таймер не нужен. По умолчанию 5 с. */
    void setPollIntervalMs(int ms);

signals:
    /*
     * Файл начат, закрыт или запись оборвалась (error не пуст: не хватило места,
     * отказал диск, часть не открылась). В режиме папки - про каждую часть.
     */
    void stateChanged(bool recording, const QString &path, const QString &error);

    /* Режим папки: часть начата (startMonoUs - её начало по монотонным часам), закрыта, удалена кольцом. */
    void partStarted(const QString &path, qint64 startMonoUs);
    void partClosed(const QString &path);
    void partDeleted(const QString &path);

    /* Индекс закрытой части (файла) построен или уже годился (ok) либо нет (error); при setIndexing. */
    void partIndexed(const QString &path, bool ok, const QString &error);

    /* Свободного места меньше порога предупреждения; один раз, пока место не освободится. */
    void spaceLow(qint64 freeBytes);

    /* Изменилось состояние записи (см. status()); при смене части и при каждой проверке. */
    void statusChanged(const um::ArchiveStatus &status);

private:
    struct Part {
        QString path;
        qint64 bytes = 0;
        qint64 startWallMs = 0; // из заголовка
        qint64 modifiedMs = 0;  // конец записи: время изменения файла
    };

    void onWriterState(bool recording, const QString &path, const QString &error);

    bool openPart(TimeUs nowMono, QString *error);
    void indexClosed(const QString &path, bool folder);
    void rotate(TimeUs nowMono);
    void closePart();
    void scan();
    QString freeName(qint64 wallMs) const;
    qint64 nextBoundary(qint64 wallMs) const;

    /*
     * Хватает ли места, чтобы писать: кольцо сначала соблюдает свои пределы и,
     * если места меньше минимума, удаляет старые части. false и объяснение в
     * error, если места меньше минимума и освободить его нечем.
     */
    bool ensureSpace(QString *error);

    /* ensureSpace по ходу записи: не хватает места - запись останавливается. Затем предупреждение. */
    bool checkSpace();
    void updateWarning();
    void enforceRing(QSet<QString> &failed);
    bool deleteOldest(QSet<QString> &failed);
    bool deletePart(const QString &path);
    void stopWithError(const QString &error);
    QString lowSpaceText(qint64 freeBytes) const;

    qint64 now() const { return m_clock(); }
    qint64 queryFree() const;
    qint64 minFree() const;
    qint64 warnFree() const;
    QString spaceDir() const { return m_folderMode ? m_folder : m_fileDir; }
    bool ring() const { return m_folderMode && m_options.limit == ArchiveLimit::Ring; }
    qint64 totalBytes() const;
    void updateTimer();
    void emitStatus();

    ArchiveWriter *m_writer;
    QTimer *m_timer;
    std::function<qint64()> m_clock;
    std::function<qint64(const QString &)> m_freeSpace;

    bool m_folderMode = false;
    ArchiveFolderOptions m_options;
    QString m_folder;          // абсолютный путь папки
    QRegularExpression m_pattern; // имя части этой приставки
    QVector<Part> m_parts;     // закрытые части этой приставки, старые первыми
    QString m_current;         // текущая часть
    qint64 m_currentStartMs = 0;
    qint64 m_boundaryMs = 0;   // когда начать следующую часть; 0 - не по времени
    QString m_note;

    QString m_fileDir;         // каталог одиночного файла
    qint64 m_fileMinFree = 2 * kGiB;
    qint64 m_fileWarnFree = 7 * kGiB;
    qint64 m_free = -1;
    bool m_warned = false;
    int m_pollMs = 5000;

    bool m_indexParts = false;
    bool m_indexFiles = false;
    bool m_indexerConnected = false;
    QString m_lastFile;          // прежний одиночный файл: следующий его продолжает
    QSet<QString> m_indexQueued; // поставлены в очередь индексов этим объектом
};

/*
 * Части архива в папке folder с приставкой prefix (пустая - с любой) по времени
 * начала записи: файлы с именем по образцу <приставка>_ГГГГ-ММ-ДД_чч-мм-сс[_N].umrec
 * и заголовком захвата unimon. Для открытия архива одним захватом.
 */
QStringList archiveParts(const QString &folder, const QString &prefix = QString());

/* Приставки частей архива в папке (по образцу имени), по алфавиту. */
QStringList archivePrefixes(const QString &folder);

} // namespace um

Q_DECLARE_METATYPE(um::ArchiveStatus)
