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
 * Большой архив, открытый по участкам (ArchiveReader, setArchive): обзор всего
 * периода (archive_overview) и сводка за любой период (archive_summary) - по
 * индексам частей, без разбора данных; подробные инструменты работают на
 * участке, загруженном load_window (не длиннее windowLimitUs()).
 *
 * Работать с запросами можно только из потока, которому принадлежит реестр.
 */

#include "unimon/core/marks.h"
#include "unimon/core/registry.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>

#include <memory>

namespace um {

class ArchiveReader;
class ArchiveWindow;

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

    /* registry - весь захват; у архива по участкам (setArchive с windowed) может быть nullptr. */
    CaptureQuery(const Registry *registry, MarkStore *marks, QObject *parent = nullptr);
    ~CaptureQuery() override;

    /*
     * Архив, открытый по участкам: инструменты archive_overview, archive_summary
     * и load_window. windowed - весь захват не разобран (реестр из конструктора не
     * используется): подробные инструменты работают на участке load_window, без
     * него отвечают ошибкой с подсказкой. Иначе реестр - весь захват, а архив даёт
     * обзор и сводку. nullptr - архива нет (инструменты архива отвечают ошибкой).
     */
    void setArchive(std::shared_ptr<const ArchiveReader> archive, bool windowed);
    std::shared_ptr<const ArchiveReader> archive() const { return m_archive; }
    bool isWindowed() const { return m_archive && m_windowed; }

    /* Наибольшая длина участка load_window; по умолчанию час. */
    void setWindowLimitUs(TimeUs us) { m_windowLimit = qMax<TimeUs>(1, us); }
    TimeUs windowLimitUs() const { return m_windowLimit; }

    /* Загруженный участок (по участкам); nullptr - не загружен. */
    const ArchiveWindow *window() const { return m_window.get(); }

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
    std::shared_ptr<const ArchiveReader> m_archive;
    bool m_windowed = false;
    TimeUs m_windowLimit = 3600000000;
    std::unique_ptr<ArchiveWindow> m_window;
    Registry m_empty; // реестр подробных инструментов, пока участок не загружен
};

} // namespace um
