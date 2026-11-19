#pragma once

/*
 * Запросы к захвату для ИИ-агента: инструменты MCP поверх реестра и меток.
 *
 * Слой не знает про транспорт: инструмент - имя и JSON-аргументы, ответ - JSON.
 * Описания инструментов (tools()) отдаются в виде, который ждёт MCP tools/list;
 * агент читает именно их, поэтому они по-английски и с единицами измерения.
 *
 * Время везде - микросекунды от начала захвата на общей оси в режиме
 * TimeMode::Device (ключи JSON оканчиваются на _us). Значение сигнала отдаётся
 * парой: "value" - сохранённое число (сырое, без масштаба; у строк его нет) и
 * "text" - то, что показывает экран. Значение после перезапуска устройства
 * неизвестно до первого отсчёта новой эпохи, см. core/trace.h.
 *
 * Работать с запросами можно только из потока, которому принадлежит реестр.
 */

#include "unimon/core/marks.h"
#include "unimon/core/registry.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>

namespace um {

class CaptureQuery : public QObject
{
    Q_OBJECT

public:
    /* Файл, из которого открыт захват; у захвата из нескольких файлов - каждый из них. */
    struct File {
        QString path;
        TimeUs startUs = 0; // начало файла на оси захвата
        TimeUs endUs = 0;   // последняя датаграмма файла на оси захвата
        bool damaged = false;
    };

    CaptureQuery(const Registry *registry, MarkStore *marks, QObject *parent = nullptr);

    /* Файлы открытого захвата для capture_info, по времени; пусто - захват не из файла. */
    void setFiles(const QVector<File> &files) { m_files = files; }
    QVector<File> files() const { return m_files; }

    /* Описания инструментов в формате MCP tools/list: name, description, inputSchema. */
    static QJsonArray tools();

    /*
     * Вызывает инструмент. Если error непуст после вызова - это ошибка (текст по-английски,
     * для агента), а результат пуст. error можно не передавать.
     */
    QJsonObject call(const QString &tool, const QJsonObject &args, QString *error);

    /* Непустая причина - все инструменты отвечают ей ошибкой (пока идёт приём, агент не работает). */
    void setBlocked(const QString &reason) { m_blocked = reason; }
    QString blocked() const { return m_blocked; }

signals:
    /* Инструмент show просит окно показать момент (from == to) или интервал. */
    void showRequested(um::TimeUs from, um::TimeUs to);

private:
    const Registry *m_registry;
    MarkStore *m_marks;
    QString m_blocked;
    QVector<File> m_files;
};

} // namespace um
