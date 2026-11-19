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
 */

#include "unimon/core/datagram.h"

#include <QFile>
#include <QObject>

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

    /* Чтение остановилось не на конце файла: хвост оборван или запись испорчена. */
    bool damaged() const { return m_damaged; }

    qint64 startWallMs() const { return m_startWallMs; }
    TimeUs startMonoUs() const { return m_startMonoUs; }

private:
    QFile m_file;
    qint64 m_startWallMs = 0;
    TimeUs m_startMonoUs = 0;
    bool m_damaged = false;
};

/* Что известно о прочитанном файле захвата. */
struct CaptureFileInfo {
    qint64 startWallMs = 0; // начало записи по календарю ПК, мс от 1970 (UTC)
    TimeUs durationUs = 0;  // от начала записи до последней датаграммы
    quint64 datagrams = 0;
    bool damaged = false;   // файл оборван или испорчен: прочитано до места порчи
};

/*
 * Прогоняет файл захвата через конвейер приёма: реестр и конвейер сбрасываются,
 * время в реестре идёт от начала файла, часы реестра встают на последней
 * датаграмме. false и текст в error, если файл не открылся или это не захват;
 * реестр тогда не трогается.
 */
bool loadCaptureFile(const QString &path, Registry *registry, Ingest *ingest, CaptureFileInfo *info = nullptr,
                     QString *error = nullptr);

} // namespace um
