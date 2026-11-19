#pragma once

/*
 * Метки захвата: места, на которые указал человек или агент.
 *
 * Метка - точка (момент времени) или интервал (отрезок) с описанием. У метки
 * может быть сигнал, на котором её поставили: это подсказка, откуда начинать
 * разбор. Время метки - на оси захвата (микросекунды от начала захвата), как
 * его видит график.
 *
 * Метки относятся к захвату, а не к графику: они общие для всех вкладок и
 * хранятся в файле рядом с файлом захвата (markFileFor). Там же лежит описание
 * захвата - свободный текст о том, что и как снималось.
 *
 * Номер метки (id) выдаётся по порядку и не переиспользуется: на метку ссылаются
 * по номеру ("метка 3"), и после удаления других меток ссылка остаётся верной.
 *
 * Формат файла (JSON, UTF-8):
 *   {
 *     "format": "unimon-marks",
 *     "version": 1,
 *     "note": "стенд 2, на 01:10 выдернули кабель",
 *     "nextId": 4,
 *     "marks": [
 *       { "id": 1, "kind": "point", "startUs": 4360123000, "endUs": 4360123000,
 *         "signal": "UTR 5/A/K_OK/STATE", "text": "залипание", "author": "user", "visible": true }
 *     ]                                   // kind: "point" | "interval"; author: "user" | "agent" | "host"
 *   }
 */

#include "unimon/core/timebase.h"

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QVector>

namespace um {

enum class MarkAuthor {
    User,
    Agent,
    Host, // программа, подключившая библиотеку (см. Monitor::addMark)
};

/* "user", "agent", "host" - как автор пишется в файл меток и отдаётся агенту. */
QString markAuthorName(MarkAuthor author);

struct Mark {
    int id = 0; // 0 - ещё не добавлена в хранилище
    bool interval = false;
    TimeUs start = 0;
    TimeUs end = 0; // у точки равно start
    QString signal; // путь сигнала, на котором метка поставлена; пусто - метка только по времени
    QString text;
    MarkAuthor author = MarkAuthor::User;
    bool visible = true; // показывать ли метку на графике

    TimeUs duration() const { return end - start; }
};

bool operator==(const Mark &a, const Mark &b);

/*
 * Ссылка на метку текстом, чтобы вставить её в переписку с агентом: номер, время
 * от начала захвата с точностью до микросекунды, длительность интервала, сигнал
 * и описание. Например:
 *   метка 3: интервал 1:12:40.123000 - 1:12:40.423000 (300 мс), сигнал UTR 5/A/K_OK/STATE - залипание
 */
QString markReference(const Mark &mark);

/* То же для момента времени без метки: "момент 1:12:40.123000, сигнал UTR 5/A/K_OK/STATE". */
QString momentReference(TimeUs time, const QString &signal);

class MarkStore : public QObject
{
    Q_OBJECT

public:
    explicit MarkStore(QObject *parent = nullptr);

    /* Метки по возрастанию начала, при равном начале - по номеру. */
    const QVector<Mark> &marks() const { return m_marks; }

    /* Метка с номером id или nullptr. Указатель живёт до следующего изменения хранилища. */
    const Mark *find(int id) const;

    /*
     * Добавляет метку и возвращает её номер; номер из mark не берётся. У точки
     * конец приравнивается к началу, у интервала концы ставятся по возрастанию.
     */
    int add(const Mark &mark);

    /* Заменяет метку с тем же номером. false, если такой нет. */
    bool update(const Mark &mark);

    bool remove(int id);

    /* Убирает все метки автора; возвращает, сколько убрано. */
    int removeByAuthor(MarkAuthor author);

    /* Описание захвата. */
    QString note() const { return m_note; }
    void setNote(const QString &note);

    /* Нет ни меток, ни описания: файл меток такому захвату не нужен. */
    bool isEmpty() const { return m_marks.isEmpty() && m_note.isEmpty(); }

    /* Стирает метки и описание, нумерация начинается с единицы. */
    void clear();

    /* Номер, который получит следующая добавленная метка. */
    int nextId() const { return m_nextId; }

    /*
     * Заменяет содержимое метками с их номерами, как при чтении файла меток:
     * метка без номера или с повтором номера пропускается, следующий номер - не
     * меньше nextId и больше всех номеров меток.
     */
    void assign(const QVector<Mark> &marks, const QString &note, int nextId);

    QJsonObject toJson() const;

    /* Заменяет содержимое. false и текст в error, если это не файл меток; содержимое тогда не меняется. */
    bool fromJson(const QJsonObject &json, QString *error = nullptr);

    bool save(const QString &path, QString *error = nullptr) const;
    bool load(const QString &path, QString *error = nullptr);

    /* Файл меток для файла захвата: рядом с ним, с добавкой ".marks.json". */
    static QString markFileFor(const QString &capturePath);

signals:
    /* Изменились метки или описание захвата. */
    void changed();

private:
    void sort();

    QVector<Mark> m_marks;
    QString m_note;
    int m_nextId = 1;
};

/*
 * Метки захвата, открытого из нескольких последовательных файлов (см.
 * planCaptureFiles в io/recorder.h). У каждого файла - части захвата - свой файл
 * меток (MarkStore::markFileFor), время в нём - от начала части. Здесь они
 * сводятся в одно хранилище на общей оси и раскладываются обратно:
 *   - номера меток в сводном хранилище выдаются заново по порядку частей и не
 *     совпадают с номерами в файлах; соответствие помнится, и метка, оставшаяся
 *     в своей части, сохраняет в файле прежний номер;
 *   - метка пишется в файл той части, в которой лежит её начало; начало в
 *     промежутке между частями - в предыдущую часть, раньше первой - в первую.
 *     Метка, перенесённая в другую часть, получает там новый номер;
 *   - описание: если оно есть у одной части или у всех частей с описанием оно
 *     одно и то же (архив в папку пишет описание в каждую часть) - оно и
 *     показывается; если разное - строками "файл: описание". Изменённое
 *     описание целиком пишется в первую часть, у остальных частей оно стирается:
 *     их текст уже вошёл в изменённый;
 *   - пишутся только файлы, содержимое которых изменилось; часть, оставшаяся без
 *     меток и описания, файл меток теряет. В испорченный файл меток части
 *     (не прочитался) ничего не пишется;
 *   - у идущей записи в папку архива части прибавляются по одной (addPart) и
 *     удаляются кольцом (removePart).
 */
class PartMarks
{
public:
    struct Part {
        QString capturePath; // файл захвата части
        TimeUs offsetUs = 0; // начало части на общей оси
    };

    /*
     * Читает файлы меток частей в store (прежнее содержимое store стирается).
     * Возвращает замечание о файлах меток, которые не прочитались; пусто - всё
     * прочитано или файлов нет.
     */
    QString load(const QVector<Part> &parts, MarkStore *store);

    /* Раскладывает метки store по файлам частей. false и текст в error, если файл не записался. */
    bool save(const MarkStore &store, QString *error = nullptr);

    /*
     * Новая часть после всех (идущая запись в папку архива): меток у неё ещё нет,
     * её файл меток появится с первой меткой, попавшей в неё. Начало части не
     * раньше начала последней.
     */
    void addPart(const Part &part);

    /*
     * Часть удалена вместе со своим файлом меток (кольцо архива). Возвращает
     * номера меток store, которые лежали в ней: в файлах их больше нет, и из store
     * их убирает тот, кто зовёт. Неизвестная часть - пустой список.
     */
    QVector<int> removePart(const QString &capturePath, const MarkStore &store);

    /* Сколько частей; 0 - метки не разложены по частям. */
    int partCount() const { return m_parts.size(); }

    /* Файл захвата первой части; пусто, если частей нет. */
    QString firstPart() const { return m_parts.isEmpty() ? QString() : m_parts.first().part.capturePath; }

    void clear();

private:
    struct State {
        Part part;
        QString marksPath;
        bool writable = true;
        QString note;
        int nextId = 1;
        QJsonObject written; // что лежит в файле меток: нетронутые файлы не переписываются
    };

    int partFor(TimeUs start) const;

    QVector<State> m_parts;
    QHash<int, QPair<int, int>> m_origin; // номер в store -> часть и номер в её файле
    QString m_note;                       // описание, как его сложили из частей или записали
};

} // namespace um
