#pragma once

/*
 * Запись сырого потока в файл захвата по команде: архив программы-хоста (файл
 * выбирает хост, и он же решает, когда закрыть его и начать следующий) и
 * временный файл захвата unimon.
 *
 * Файл - обычный захват unimon (.umrec, см. recorder.h): его открывают unimon и
 * unimon_mcp. Каждый файл самодостаточен: в его начало пишутся схемы всех
 * устройств, которые уже присылали схему, поэтому файл, начатый посреди работы,
 * разбирается целиком, даже если устройство схему в нём больше не прислало.
 * Схемы запоминаются здесь же, из проходящего потока, без разбора данных.
 *
 * Рядом с файлом ведётся файл меток (MarkStore::markFileFor): метки, которые
 * ставит хост, и описание файла. Время метки - от начала файла. Появляется он
 * только с первой меткой или описанием.
 *
 * Живёт в потоке ввода-вывода, рядом с источниками: смена файла происходит между
 * двумя пачками датаграмм, и ни одна датаграмма не теряется и не попадает в оба
 * файла.
 *
 * Файлами управляет ArchiveFolder (archivefolder.h): папка с частями и сторож
 * свободного места; Engine и Monitor открывают и закрывают файлы через неё.
 */

#include "unimon/core/datagram.h"
#include "unimon/core/marks.h"
#include "unimon/io/recorder.h"

#include <QHash>
#include <QObject>

#include <map>

namespace um {

class ArchiveWriter : public QObject
{
    Q_OBJECT

public:
    explicit ArchiveWriter(QObject *parent = nullptr);

    /*
     * Закрывает текущий файл (если он есть) и начинает новый: заголовок, схемы
     * известных устройств, дальше поток. Пустой path - только закрыть. Время
     * начала - nowMono по монотонным часам ПК. false и текст в error, если файл
     * не открылся; запись тогда не идёт.
     */
    bool open(const QString &path, TimeUs nowMono, QString *error = nullptr);
    void close();

    /* Закрывает файл, как close(), но сообщает о закрытии с ошибкой error: запись оборвана. */
    void abort(const QString &error);

    bool isRecording() const { return m_recorder.isRecording(); }
    QString path() const { return m_path; }

    /* Начало текущего файла: монотонные часы ПК, мкс, и календарь, мс от 1970 (UTC). */
    TimeUs startMono() const { return m_startMono; }
    qint64 startWallMs() const { return m_startWallMs; }

    /* Сколько байт записано в текущий файл; -1, если запись не идёт. */
    qint64 size() const { return m_recorder.position(); }

    /*
     * Метка в текущем файле. Время в mark - от начала файла, автор ставится
     * MarkAuthor::Host. Возвращает номер метки; 0 и текст в error, если файла нет
     * или файл меток не записался.
     */
    int addMark(Mark mark, QString *error = nullptr);

    /* Описание текущего файла (что и как снималось). */
    bool setNote(const QString &note, QString *error = nullptr);

    /* Сколько разных сообщений схем запомнено (для тестов и отладки). */
    int knownSchemaMessages() const;

    /*
     * Забыть запомненные схемы: следующий файл начнётся без них, пока устройства
     * не пришлют схему снова.
     */
    void forgetSchemas() { m_schemas.clear(); }

public slots:
    void write(const QVector<um::Datagram> &batch);

signals:
    /* Запись начата, закончена или оборвалась; error пуст, если всё в порядке. */
    void stateChanged(bool recording, const QString &path, const QString &error);

private:
    /* Сообщения схемы одного потока устройства: все части схемы с последним хешем. */
    struct StreamSchema {
        quint32 hash = 0;
        QVector<Datagram> parts;
    };

    void remember(const Datagram &d);
    bool saveMarks(QString *error);
    void onRecorderState(bool recording, const QString &path, const QString &error);

    static constexpr int kMaxPartsPerStream = 256;
    static constexpr size_t kMaxStreams = 1024;

    Recorder m_recorder;
    QString m_path;
    TimeUs m_startMono = 0;
    qint64 m_startWallMs = 0;
    MarkStore m_marks;
    QString m_lastError;
    std::map<quint64, StreamSchema> m_schemas; // ключ - адрес отправителя << 16 | номер источника
};

} // namespace um
